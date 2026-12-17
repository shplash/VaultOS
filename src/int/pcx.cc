#include "int/pcx.h"

#include <stdio.h>
#include <string.h>

#include "int/memdbg.h"
#include "plib/db/db.h"

namespace fallout {

typedef struct PcxHeader {
    unsigned char identifier;
    unsigned char version;
    unsigned char encoding;
    unsigned char bitsPerPixel;
    short minX;
    short minY;
    short maxX;
    short maxY;
    short horizontalResolution;
    short verticalResolution;
    unsigned char palette[48];
    unsigned char reserved1;
    unsigned char planeCount;
    short bytesPerLine;
    short paletteType;
    short horizontalScreenSize;
    short verticalScreenSize;
    unsigned char reserved2[54];
} PcxHeader;

static short getWord(DB_FILE* stream);
static void readPcxHeader(PcxHeader* pcxHeader, DB_FILE* stream);
static int pcxDecodeScanline(unsigned char* data, int size, DB_FILE* stream);
static int readPcxVgaPalette(PcxHeader* pcxHeader, unsigned char* palette, DB_FILE* stream);

// 0x506320
static unsigned char runcount = 0;

// 0x506321
static unsigned char runvalue = 0;

// 0x486160
static short getWord(DB_FILE* stream)
{
    short value = 0;
    db_fread(&value, sizeof(value), 1, stream);
    return value;
}

// 0x486184
static void readPcxHeader(PcxHeader* pcxHeader, DB_FILE* stream)
{
    pcxHeader->identifier = db_fgetc(stream);
    pcxHeader->version = db_fgetc(stream);
    pcxHeader->encoding = db_fgetc(stream);
    pcxHeader->bitsPerPixel = db_fgetc(stream);
    pcxHeader->minX = getWord(stream);
    pcxHeader->minY = getWord(stream);
    pcxHeader->maxX = getWord(stream);
    pcxHeader->maxY = getWord(stream);
    pcxHeader->horizontalResolution = getWord(stream);
    pcxHeader->verticalResolution = getWord(stream);

    for (int index = 0; index < 48; index++) {
        pcxHeader->palette[index] = db_fgetc(stream);
    }

    pcxHeader->reserved1 = db_fgetc(stream);
    pcxHeader->planeCount = db_fgetc(stream);
    pcxHeader->bytesPerLine = getWord(stream);
    pcxHeader->paletteType = getWord(stream);
    pcxHeader->horizontalScreenSize = getWord(stream);
    pcxHeader->verticalScreenSize = getWord(stream);

    for (int index = 0; index < 54; index++) {
        pcxHeader->reserved2[index] = db_fgetc(stream);
    }
}

// 0x48631C
static int pcxDecodeScanline(unsigned char* data, int size, DB_FILE* stream)
{
    unsigned char runLength = runcount;
    unsigned char value = runvalue;

    int uncompressedSize = 0;
    int index = 0;
    if (data == NULL || size <= 0) {
        return 0;
    }
    do {
        uncompressedSize += runLength;
        while (runLength > 0 && index < size) {
            data[index] = value;
            runLength--;
            index++;
        }

        runcount = runLength;
        runvalue = value;

        if (runLength != 0) {
            uncompressedSize -= runLength;
            break;
        }

        int ch = db_fgetc(stream);
        if (ch == EOF) {
            // Truncated image: zero-fill the rest of the scanline.
            while (index < size) {
                data[index++] = 0;
            }
            runcount = 0;
            runvalue = 0;
            return uncompressedSize;
        }
        value = (unsigned char)ch;
        if ((value & 0xC0) == 0xC0) {
            runcount = value & 0x3F;
            ch = db_fgetc(stream);
            value = ch == EOF ? 0 : (unsigned char)ch;
            runLength = runcount;
        } else {
            runLength = 1;
        }
    } while (index < size);

    runcount = runLength;
    runvalue = value;

    return uncompressedSize;
}

// 0x4863CC
static int readPcxVgaPalette(PcxHeader* pcxHeader, unsigned char* palette, DB_FILE* stream)
{
    if (pcxHeader->version != 5 || palette == NULL) {
        return 0;
    }

    long pos = db_ftell(stream);
    long size = db_filelength(stream);
    if (size < 769) {
        return 0;
    }
    db_fseek(stream, size - 769, SEEK_SET);
    if (db_fgetc(stream) != 12) {
        db_fseek(stream, pos, SEEK_SET);
        return 0;
    }

    for (int index = 0; index < 768; index++) {
        palette[index] = db_fgetc(stream);
    }

    db_fseek(stream, pos, SEEK_SET);

    return 1;
}

// 0x486444
unsigned char* loadPCX(const char* path, int* widthPtr, int* heightPtr, unsigned char* palette)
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

    DB_FILE* stream = db_fopen(path, "rb");
    if (stream == NULL) {
        return NULL;
    }
    if (db_filelength(stream) < 128) {
        db_fclose(stream);
        return NULL;
    }

    PcxHeader pcxHeader;
    readPcxHeader(&pcxHeader, stream);

    int width = pcxHeader.maxX - pcxHeader.minX + 1;
    int height = pcxHeader.maxY - pcxHeader.minY + 1;
    int bytesPerLine = pcxHeader.planeCount * pcxHeader.bytesPerLine;

    // Only 8-bit indexed PCX is supported by every caller. Validate the
    // header before allocating/decoding (audit Scope B C11): dimensions
    // sane, scanline at least as wide as the image, checked product.
    if (pcxHeader.identifier != 0x0A
        || (pcxHeader.encoding != 0 && pcxHeader.encoding != 1)
        || pcxHeader.bitsPerPixel != 8
        || pcxHeader.planeCount != 1
        || width < 1 || width > 16384
        || height < 1 || height > 16384
        || (long long)width * height > 64LL * 1024 * 1024
        || pcxHeader.bytesPerLine < width
        || bytesPerLine < width || bytesPerLine > 32768) {
        db_fclose(stream);
        return NULL;
    }

    unsigned char* data = (unsigned char*)mycalloc((size_t)width * height, 1, __FILE__, __LINE__);
    unsigned char* row = (unsigned char*)mymalloc(bytesPerLine, __FILE__, __LINE__);
    if (data == NULL || row == NULL) {
        db_fclose(stream);
        return NULL;
    }

    runcount = 0;
    runvalue = 0;

    for (int y = 0; y < height; y++) {
        pcxDecodeScanline(row, bytesPerLine, stream);
        memcpy(data + (size_t)y * width, row, width);
    }
    myfree(row, __FILE__, __LINE__);

    readPcxVgaPalette(&pcxHeader, palette, stream);

    db_fclose(stream);

    *widthPtr = width;
    *heightPtr = height;
    return data;
}

} // namespace fallout

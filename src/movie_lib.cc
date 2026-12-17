// NOTE: This module is completely standalone. It does not have external
// dependencies and uses __cdecl calling convention, which probably means it
// was implemented as a separate library and linked statically.
//
// The MVE stream is treated as untrusted input: every record, chunk, palette
// range, audio length and video block is bounds-checked against the buffer it
// was read from, and malformed streams end the movie with a negative status
// instead of reading or writing out of bounds.

#include "movie_lib.h"

#include <algorithm>
#include <chrono>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <vector>

#include "audio_engine.h"

namespace fallout {

typedef struct STRUCT_6B3690 {
    void* field_0;
    unsigned int field_4;
    int field_8;
    // Free proc that owns field_0, captured at allocation time so changing
    // the registered procs between alloc and free cannot mismatch allocators.
    MveFreeFunc* freeProc;
} STRUCT_6B3690;

static void _MVE_MemInit(STRUCT_6B3690* a1, unsigned int a2, void* a3);
static void _MVE_MemFree(STRUCT_6B3690* a1);
static void _do_nothing_2(SDL_Surface* a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8, int a9);
static int _ioReset(void* handle);
static void* _ioRead(int size);
static void* _MVE_MemAlloc(STRUCT_6B3690* a1, unsigned int a2);
static unsigned char* _ioNextRecord();
static int _syncWait();
static int _syncInit(int a1, int a2);
static void _syncReset(int64_t durationUs);
static int _MVE_sndConfigure(int a1, int a2, int a3, int a4, int a5, int a6);
static void _MVE_sndReset();
static void _MVE_sndSync();
static int _syncWaitLevel(int64_t offsetUs);
static bool _CallsSndBuff_Loc(unsigned char* a1, size_t srcAvail, int a2);
static bool _MVE_sndAdd(unsigned char* dest, unsigned char* src, size_t srcAvail, int outBytes);
static void _MVE_sndResume();
static int _nfConfig(int a1, int a2, int a3, int a4);
static bool movieLockSurfaces();
static void movieUnlockSurfaces();
static void movieSwapSurfaces();
static bool _sfShowFrame(int a1, int a2, int a3);
static void _SetPalette_1(int a1, int a2);
static void _SetPalette_(int a1, int a2);
static bool _palMakeSynthPalette(int a1, int a2, int a3, int a4, int a5, int a6);
static bool _palLoadPalette(unsigned char* palette, size_t paletteAvail, int a2, int a3);
static void _syncRelease();
static void _ioRelease();
static void _nfRelease();
static int _MVE_sndDecompM16(unsigned char* a1, const unsigned char* a2, int a3, int a4);
static int _MVE_sndDecompS16(unsigned char* a1, const unsigned char* a2, int a3, int a4);
static void _nfPkConfig();
static bool _nfPkDecomp(unsigned char* a1, unsigned char* a1End, unsigned char* a2, unsigned char* a2End, int a3, int a4, int a5, int a6);

static constexpr uint16_t loadUInt16LE(const uint8_t* b);
static constexpr uint32_t loadUInt32LE(const uint8_t* b);
static int getOffset(uint16_t v);

static inline void storeUInt16LE(unsigned char* b, uint16_t v)
{
    b[0] = static_cast<unsigned char>(v & 0xFF);
    b[1] = static_cast<unsigned char>((v >> 8) & 0xFF);
}

static inline void storeUInt32LE(unsigned char* b, uint32_t v)
{
    b[0] = static_cast<unsigned char>(v & 0xFF);
    b[1] = static_cast<unsigned char>((v >> 8) & 0xFF);
    b[2] = static_cast<unsigned char>((v >> 16) & 0xFF);
    b[3] = static_cast<unsigned char>((v >> 24) & 0xFF);
}

// 16-bit little-endian field `index` of a chunk payload. Callers must have
// already checked that the payload is long enough.
static inline int chunkField16(const unsigned char* payload, int index)
{
    return loadUInt16LE(payload + 2 * index);
}

static bool paletteRangeValid(int start, int count)
{
    return start >= 0 && count >= 0 && start <= 256 && count <= 256 - start;
}

static int clampInt(int value, int low, int high)
{
    return std::max(low, std::min(value, high));
}

// 0x51EBDC
static int dword_51EBDC = 4;

// 0x51EBE0
static unsigned short word_51EBE0[256] = {
    // clang-format off
    0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007,
    0x0008, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E, 0x000F,
    0x0010, 0x0011, 0x0012, 0x0013, 0x0014, 0x0015, 0x0016, 0x0017,
    0x0018, 0x0019, 0x001A, 0x001B, 0x001C, 0x001D, 0x001E, 0x001F,
    0x0020, 0x0021, 0x0022, 0x0023, 0x0024, 0x0025, 0x0026, 0x0027,
    0x0028, 0x0029, 0x002A, 0x002B, 0x002F, 0x0033, 0x0038, 0x003D,
    0x0042, 0x0048, 0x004F, 0x0056, 0x005E, 0x0066, 0x0070, 0x007A,
    0x0085, 0x0091, 0x009E, 0x00AD, 0x00BD, 0x00CE, 0x00E1, 0x00F5,
    0x010B, 0x0124, 0x013E, 0x015C, 0x017B, 0x019E, 0x01C4, 0x01ED,
    0x021A, 0x024B, 0x0280, 0x02BB, 0x02FB, 0x0340, 0x038C, 0x03DF,
    0x0439, 0x049C, 0x0508, 0x057D, 0x05FE, 0x0689, 0x0722, 0x07C9,
    0x087F, 0x0945, 0x0A1E, 0x0B0A, 0x0C0C, 0x0D25, 0x0E58, 0x0FA8,
    0x1115, 0x12A4, 0x1458, 0x1633, 0x183A, 0x1A6F, 0x1CD9, 0x1F7B,
    0x225A, 0x257D, 0x28E8, 0x2CA4, 0x30B7, 0x3529, 0x3A03, 0x3F4E,
    0x4515, 0x4B62, 0x5244, 0x59C5, 0x61F6, 0x6AE7, 0x74A8, 0x7F4D,
    0x8AEB, 0x9798, 0xA56E, 0xB486, 0xC4FF, 0xD6F9, 0xEA97, 0xFFFF,
    0x0001, 0x0001, 0x1569, 0x2907, 0x3B01, 0x4B7A, 0x5A92, 0x6868,
    0x7515, 0x80B3, 0x8B58, 0x9519, 0x9E0A, 0xA63B, 0xADBC, 0xB49E,
    0xBAEB, 0xC0B2, 0xC5FD, 0xCAD7, 0xCF49, 0xD35C, 0xD718, 0xDA83,
    0xDDA6, 0xE085, 0xE327, 0xE591, 0xE7C6, 0xE9CD, 0xEBA8, 0xED5C,
    0xEEEB, 0xF058, 0xF1A8, 0xF2DB, 0xF3F4, 0xF4F6, 0xF5E2, 0xF6BB,
    0xF781, 0xF837, 0xF8DE, 0xF977, 0xFA02, 0xFA83, 0xFAF8, 0xFB64,
    0xFBC7, 0xFC21, 0xFC74, 0xFCC0, 0xFD05, 0xFD45, 0xFD80, 0xFDB5,
    0xFDE6, 0xFE13, 0xFE3C, 0xFE62, 0xFE85, 0xFEA4, 0xFEC2, 0xFEDC,
    0xFEF5, 0xFF0B, 0xFF1F, 0xFF32, 0xFF43, 0xFF53, 0xFF62, 0xFF6F,
    0xFF7B, 0xFF86, 0xFF90, 0xFF9A, 0xFFA2, 0xFFAA, 0xFFB1, 0xFFB8,
    0xFFBE, 0xFFC3, 0xFFC8, 0xFFCD, 0xFFD1, 0xFFD5, 0xFFD6, 0xFFD7,
    0xFFD8, 0xFFD9, 0xFFDA, 0xFFDB, 0xFFDC, 0xFFDD, 0xFFDE, 0xFFDF,
    0xFFE0, 0xFFE1, 0xFFE2, 0xFFE3, 0xFFE4, 0xFFE5, 0xFFE6, 0xFFE7,
    0xFFE8, 0xFFE9, 0xFFEA, 0xFFEB, 0xFFEC, 0xFFEE, 0xFFED, 0xFFEF,
    0xFFF0, 0xFFF1, 0xFFF2, 0xFFF3, 0xFFF4, 0xFFF5, 0xFFF6, 0xFFF7,
    0xFFF8, 0xFFF9, 0xFFFA, 0xFFFB, 0xFFFC, 0xFFFD, 0xFFFE, 0xFFFF,
    // clang-format on
};

// 0x51EDE4
static int _sync_active = 0;

// 0x51EDE8
static int _sync_late = 0;

// 0x51EDEC
static int _sync_FrameDropped = 0;

// 0x51EDF8
static int gMovieLibVolume = 0;

// 0x51EDFC
static int gMovieLibPan = 0;

// 0x51EE08
static MovieShowFrameProc* _sf_ShowFrame = _do_nothing_2;

// 0x51EE0C

// TODO: There is a default function (not yet implemented).
//
// 0x51EE14
static void (*_pal_SetPalette)(unsigned char*, int, int) = NULL;

// 0x51EE18
static int _rm_hold = 0;

// 0x51EE1C
static int _rm_active = 0;

// 0x51EE20

// 0x51F018
static int dword_51F018[256];

// 0x51F418
static unsigned short word_51F418[256] = {
    // clang-format off
    0xF8F8, 0xF8F9, 0xF8FA, 0xF8FB, 0xF8FC, 0xF8FD, 0xF8FE, 0xF8FF,
    0xF800, 0xF801, 0xF802, 0xF803, 0xF804, 0xF805, 0xF806, 0xF807,
    0xF9F8, 0xF9F9, 0xF9FA, 0xF9FB, 0xF9FC, 0xF9FD, 0xF9FE, 0xF9FF,
    0xF900, 0xF901, 0xF902, 0xF903, 0xF904, 0xF905, 0xF906, 0xF907,
    0xFAF8, 0xFAF9, 0xFAFA, 0xFAFB, 0xFAFC, 0xFAFD, 0xFAFE, 0xFAFF,
    0xFA00, 0xFA01, 0xFA02, 0xFA03, 0xFA04, 0xFA05, 0xFA06, 0xFA07,
    0xFBF8, 0xFBF9, 0xFBFA, 0xFBFB, 0xFBFC, 0xFBFD, 0xFBFE, 0xFBFF,
    0xFB00, 0xFB01, 0xFB02, 0xFB03, 0xFB04, 0xFB05, 0xFB06, 0xFB07,
    0xFCF8, 0xFCF9, 0xFCFA, 0xFCFB, 0xFCFC, 0xFCFD, 0xFCFE, 0xFCFF,
    0xFC00, 0xFC01, 0xFC02, 0xFC03, 0xFC04, 0xFC05, 0xFC06, 0xFC07,
    0xFDF8, 0xFDF9, 0xFDFA, 0xFDFB, 0xFDFC, 0xFDFD, 0xFDFE, 0xFDFF,
    0xFD00, 0xFD01, 0xFD02, 0xFD03, 0xFD04, 0xFD05, 0xFD06, 0xFD07,
    0xFEF8, 0xFEF9, 0xFEFA, 0xFEFB, 0xFEFC, 0xFEFD, 0xFEFE, 0xFEFF,
    0xFE00, 0xFE01, 0xFE02, 0xFE03, 0xFE04, 0xFE05, 0xFE06, 0xFE07,
    0xFFF8, 0xFFF9, 0xFFFA, 0xFFFB, 0xFFFC, 0xFFFD, 0xFFFE, 0xFFFF,
    0xFF00, 0xFF01, 0xFF02, 0xFF03, 0xFF04, 0xFF05, 0xFF06, 0xFF07,
    0x00F8, 0x00F9, 0x00FA, 0x00FB, 0x00FC, 0x00FD, 0x00FE, 0x00FF,
    0x0000, 0x0001, 0x0002, 0x0003, 0x0004, 0x0005, 0x0006, 0x0007,
    0x01F8, 0x01F9, 0x01FA, 0x01FB, 0x01FC, 0x01FD, 0x01FE, 0x01FF,
    0x0100, 0x0101, 0x0102, 0x0103, 0x0104, 0x0105, 0x0106, 0x0107,
    0x02F8, 0x02F9, 0x02FA, 0x02FB, 0x02FC, 0x02FD, 0x02FE, 0x02FF,
    0x0200, 0x0201, 0x0202, 0x0203, 0x0204, 0x0205, 0x0206, 0x0207,
    0x03F8, 0x03F9, 0x03FA, 0x03FB, 0x03FC, 0x03FD, 0x03FE, 0x03FF,
    0x0300, 0x0301, 0x0302, 0x0303, 0x0304, 0x0305, 0x0306, 0x0307,
    0x04F8, 0x04F9, 0x04FA, 0x04FB, 0x04FC, 0x04FD, 0x04FE, 0x04FF,
    0x0400, 0x0401, 0x0402, 0x0403, 0x0404, 0x0405, 0x0406, 0x0407,
    0x05F8, 0x05F9, 0x05FA, 0x05FB, 0x05FC, 0x05FD, 0x05FE, 0x05FF,
    0x0500, 0x0501, 0x0502, 0x0503, 0x0504, 0x0505, 0x0506, 0x0507,
    0x06F8, 0x06F9, 0x06FA, 0x06FB, 0x06FC, 0x06FD, 0x06FE, 0x06FF,
    0x0600, 0x0601, 0x0602, 0x0603, 0x0604, 0x0605, 0x0606, 0x0607,
    0x07F8, 0x07F9, 0x07FA, 0x07FB, 0x07FC, 0x07FD, 0x07FE, 0x07FF,
    0x0700, 0x0701, 0x0702, 0x0703, 0x0704, 0x0705, 0x0706, 0x0707,
    // clang-format on
};

// 0x51F618
static unsigned short word_51F618[256] = {
    // clang-format off
    0x0008, 0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x000E, 0x0108,
    0x0109, 0x010A, 0x010B, 0x010C, 0x010D, 0x010E, 0x0208, 0x0209,
    0x020A, 0x020B, 0x020C, 0x020D, 0x020E, 0x0308, 0x0309, 0x030A,
    0x030B, 0x030C, 0x030D, 0x030E, 0x0408, 0x0409, 0x040A, 0x040B,
    0x040C, 0x040D, 0x040E, 0x0508, 0x0509, 0x050A, 0x050B, 0x050C,
    0x050D, 0x050E, 0x0608, 0x0609, 0x060A, 0x060B, 0x060C, 0x060D,
    0x060E, 0x0708, 0x0709, 0x070A, 0x070B, 0x070C, 0x070D, 0x070E,
    0x08F2, 0x08F3, 0x08F4, 0x08F5, 0x08F6, 0x08F7, 0x08F8, 0x08F9,
    0x08FA, 0x08FB, 0x08FC, 0x08FD, 0x08FE, 0x08FF, 0x0800, 0x0801,
    0x0802, 0x0803, 0x0804, 0x0805, 0x0806, 0x0807, 0x0808, 0x0809,
    0x080A, 0x080B, 0x080C, 0x080D, 0x080E, 0x09F2, 0x09F3, 0x09F4,
    0x09F5, 0x09F6, 0x09F7, 0x09F8, 0x09F9, 0x09FA, 0x09FB, 0x09FC,
    0x09FD, 0x09FE, 0x09FF, 0x0900, 0x0901, 0x0902, 0x0903, 0x0904,
    0x0905, 0x0906, 0x0907, 0x0908, 0x0909, 0x090A, 0x090B, 0x090C,
    0x090D, 0x090E, 0x0AF2, 0x0AF3, 0x0AF4, 0x0AF5, 0x0AF6, 0x0AF7,
    0x0AF8, 0x0AF9, 0x0AFA, 0x0AFB, 0x0AFC, 0x0AFD, 0x0AFE, 0x0AFF,
    0x0A00, 0x0A01, 0x0A02, 0x0A03, 0x0A04, 0x0A05, 0x0A06, 0x0A07,
    0x0A08, 0x0A09, 0x0A0A, 0x0A0B, 0x0A0C, 0x0A0D, 0x0A0E, 0x0BF2,
    0x0BF3, 0x0BF4, 0x0BF5, 0x0BF6, 0x0BF7, 0x0BF8, 0x0BF9, 0x0BFA,
    0x0BFB, 0x0BFC, 0x0BFD, 0x0BFE, 0x0BFF, 0x0B00, 0x0B01, 0x0B02,
    0x0B03, 0x0B04, 0x0B05, 0x0B06, 0x0B07, 0x0B08, 0x0B09, 0x0B0A,
    0x0B0B, 0x0B0C, 0x0B0D, 0x0B0E, 0x0CF2, 0x0CF3, 0x0CF4, 0x0CF5,
    0x0CF6, 0x0CF7, 0x0CF8, 0x0CF9, 0x0CFA, 0x0CFB, 0x0CFC, 0x0CFD,
    0x0CFE, 0x0CFF, 0x0C00, 0x0C01, 0x0C02, 0x0C03, 0x0C04, 0x0C05,
    0x0C06, 0x0C07, 0x0C08, 0x0C09, 0x0C0A, 0x0C0B, 0x0C0C, 0x0C0D,
    0x0C0E, 0x0DF2, 0x0DF3, 0x0DF4, 0x0DF5, 0x0DF6, 0x0DF7, 0x0DF8,
    0x0DF9, 0x0DFA, 0x0DFB, 0x0DFC, 0x0DFD, 0x0DFE, 0x0DFF, 0x0D00,
    0x0D01, 0x0D02, 0x0D03, 0x0D04, 0x0D05, 0x0D06, 0x0D07, 0x0D08,
    0x0D09, 0x0D0A, 0x0D0B, 0x0D0C, 0x0D0D, 0x0D0E, 0x0EF2, 0x0EF3,
    0x0EF4, 0x0EF5, 0x0EF6, 0x0EF7, 0x0EF8, 0x0EF9, 0x0EFA, 0x0EFB,
    0x0EFC, 0x0EFD, 0x0EFE, 0x0EFF, 0x0E00, 0x0E01, 0x0E02, 0x0E03,
    0x0E04, 0x0E05, 0x0E06, 0x0E07, 0x0E08, 0x0E09, 0x0E0A, 0x0E0B,
    // clang-format on
};

// 0x51F818
static unsigned int _$$R0053[16] = {
    // clang-format off
    0xC3C3C3C3, 0xC3C3C1C3, 0xC3C3C3C1, 0xC3C3C1C1, 0xC1C3C3C3, 0xC1C3C1C3, 0xC1C3C3C1, 0xC1C3C1C1,
    0xC3C1C3C3, 0xC3C1C1C3, 0xC3C1C3C1, 0xC3C1C1C1, 0xC1C1C3C3, 0xC1C1C1C3, 0xC1C1C3C1, 0xC1C1C1C1,
    // clang-format on
};

// 0x51F858
static unsigned int _$$R0004[256] = {
    // clang-format off
    0xC3C3C3C3, 0xC3C3C2C3, 0xC3C3C1C3, 0xC3C3C5C3, 0xC3C3C3C2, 0xC3C3C2C2, 0xC3C3C1C2, 0xC3C3C5C2,
    0xC3C3C3C1, 0xC3C3C2C1, 0xC3C3C1C1, 0xC3C3C5C1, 0xC3C3C3C5, 0xC3C3C2C5, 0xC3C3C1C5, 0xC3C3C5C5,
    0xC2C3C3C3, 0xC2C3C2C3, 0xC2C3C1C3, 0xC2C3C5C3, 0xC2C3C3C2, 0xC2C3C2C2, 0xC2C3C1C2, 0xC2C3C5C2,
    0xC2C3C3C1, 0xC2C3C2C1, 0xC2C3C1C1, 0xC2C3C5C1, 0xC2C3C3C5, 0xC2C3C2C5, 0xC2C3C1C5, 0xC2C3C5C5,
    0xC1C3C3C3, 0xC1C3C2C3, 0xC1C3C1C3, 0xC1C3C5C3, 0xC1C3C3C2, 0xC1C3C2C2, 0xC1C3C1C2, 0xC1C3C5C2,
    0xC1C3C3C1, 0xC1C3C2C1, 0xC1C3C1C1, 0xC1C3C5C1, 0xC1C3C3C5, 0xC1C3C2C5, 0xC1C3C1C5, 0xC1C3C5C5,
    0xC5C3C3C3, 0xC5C3C2C3, 0xC5C3C1C3, 0xC5C3C5C3, 0xC5C3C3C2, 0xC5C3C2C2, 0xC5C3C1C2, 0xC5C3C5C2,
    0xC5C3C3C1, 0xC5C3C2C1, 0xC5C3C1C1, 0xC5C3C5C1, 0xC5C3C3C5, 0xC5C3C2C5, 0xC5C3C1C5, 0xC5C3C5C5,
    0xC3C2C3C3, 0xC3C2C2C3, 0xC3C2C1C3, 0xC3C2C5C3, 0xC3C2C3C2, 0xC3C2C2C2, 0xC3C2C1C2, 0xC3C2C5C2,
    0xC3C2C3C1, 0xC3C2C2C1, 0xC3C2C1C1, 0xC3C2C5C1, 0xC3C2C3C5, 0xC3C2C2C5, 0xC3C2C1C5, 0xC3C2C5C5,
    0xC2C2C3C3, 0xC2C2C2C3, 0xC2C2C1C3, 0xC2C2C5C3, 0xC2C2C3C2, 0xC2C2C2C2, 0xC2C2C1C2, 0xC2C2C5C2,
    0xC2C2C3C1, 0xC2C2C2C1, 0xC2C2C1C1, 0xC2C2C5C1, 0xC2C2C3C5, 0xC2C2C2C5, 0xC2C2C1C5, 0xC2C2C5C5,
    0xC1C2C3C3, 0xC1C2C2C3, 0xC1C2C1C3, 0xC1C2C5C3, 0xC1C2C3C2, 0xC1C2C2C2, 0xC1C2C1C2, 0xC1C2C5C2,
    0xC1C2C3C1, 0xC1C2C2C1, 0xC1C2C1C1, 0xC1C2C5C1, 0xC1C2C3C5, 0xC1C2C2C5, 0xC1C2C1C5, 0xC1C2C5C5,
    0xC5C2C3C3, 0xC5C2C2C3, 0xC5C2C1C3, 0xC5C2C5C3, 0xC5C2C3C2, 0xC5C2C2C2, 0xC5C2C1C2, 0xC5C2C5C2,
    0xC5C2C3C1, 0xC5C2C2C1, 0xC5C2C1C1, 0xC5C2C5C1, 0xC5C2C3C5, 0xC5C2C2C5, 0xC5C2C1C5, 0xC5C2C5C5,
    0xC3C1C3C3, 0xC3C1C2C3, 0xC3C1C1C3, 0xC3C1C5C3, 0xC3C1C3C2, 0xC3C1C2C2, 0xC3C1C1C2, 0xC3C1C5C2,
    0xC3C1C3C1, 0xC3C1C2C1, 0xC3C1C1C1, 0xC3C1C5C1, 0xC3C1C3C5, 0xC3C1C2C5, 0xC3C1C1C5, 0xC3C1C5C5,
    0xC2C1C3C3, 0xC2C1C2C3, 0xC2C1C1C3, 0xC2C1C5C3, 0xC2C1C3C2, 0xC2C1C2C2, 0xC2C1C1C2, 0xC2C1C5C2,
    0xC2C1C3C1, 0xC2C1C2C1, 0xC2C1C1C1, 0xC2C1C5C1, 0xC2C1C3C5, 0xC2C1C2C5, 0xC2C1C1C5, 0xC2C1C5C5,
    0xC1C1C3C3, 0xC1C1C2C3, 0xC1C1C1C3, 0xC1C1C5C3, 0xC1C1C3C2, 0xC1C1C2C2, 0xC1C1C1C2, 0xC1C1C5C2,
    0xC1C1C3C1, 0xC1C1C2C1, 0xC1C1C1C1, 0xC1C1C5C1, 0xC1C1C3C5, 0xC1C1C2C5, 0xC1C1C1C5, 0xC1C1C5C5,
    0xC5C1C3C3, 0xC5C1C2C3, 0xC5C1C1C3, 0xC5C1C5C3, 0xC5C1C3C2, 0xC5C1C2C2, 0xC5C1C1C2, 0xC5C1C5C2,
    0xC5C1C3C1, 0xC5C1C2C1, 0xC5C1C1C1, 0xC5C1C5C1, 0xC5C1C3C5, 0xC5C1C2C5, 0xC5C1C1C5, 0xC5C1C5C5,
    0xC3C5C3C3, 0xC3C5C2C3, 0xC3C5C1C3, 0xC3C5C5C3, 0xC3C5C3C2, 0xC3C5C2C2, 0xC3C5C1C2, 0xC3C5C5C2,
    0xC3C5C3C1, 0xC3C5C2C1, 0xC3C5C1C1, 0xC3C5C5C1, 0xC3C5C3C5, 0xC3C5C2C5, 0xC3C5C1C5, 0xC3C5C5C5,
    0xC2C5C3C3, 0xC2C5C2C3, 0xC2C5C1C3, 0xC2C5C5C3, 0xC2C5C3C2, 0xC2C5C2C2, 0xC2C5C1C2, 0xC2C5C5C2,
    0xC2C5C3C1, 0xC2C5C2C1, 0xC2C5C1C1, 0xC2C5C5C1, 0xC2C5C3C5, 0xC2C5C2C5, 0xC2C5C1C5, 0xC2C5C5C5,
    0xC1C5C3C3, 0xC1C5C2C3, 0xC1C5C1C3, 0xC1C5C5C3, 0xC1C5C3C2, 0xC1C5C2C2, 0xC1C5C1C2, 0xC1C5C5C2,
    0xC1C5C3C1, 0xC1C5C2C1, 0xC1C5C1C1, 0xC1C5C5C1, 0xC1C5C3C5, 0xC1C5C2C5, 0xC1C5C1C5, 0xC1C5C5C5,
    0xC5C5C3C3, 0xC5C5C2C3, 0xC5C5C1C3, 0xC5C5C5C3, 0xC5C5C3C2, 0xC5C5C2C2, 0xC5C5C1C2, 0xC5C5C5C2,
    0xC5C5C3C1, 0xC5C5C2C1, 0xC5C5C1C1, 0xC5C5C5C1, 0xC5C5C3C5, 0xC5C5C2C5, 0xC5C5C1C5, 0xC5C5C5C5,
    // clang-format on
};

// 0x51FC58
static unsigned int _$$R0063[256] = {
    // clang-format off
    0xE3C3E3C3, 0xE3C7E3C3, 0xE3C1E3C3, 0xE3C5E3C3, 0xE7C3E3C3, 0xE7C7E3C3, 0xE7C1E3C3, 0xE7C5E3C3,
    0xE1C3E3C3, 0xE1C7E3C3, 0xE1C1E3C3, 0xE1C5E3C3, 0xE5C3E3C3, 0xE5C7E3C3, 0xE5C1E3C3, 0xE5C5E3C3,
    0xE3C3E3C7, 0xE3C7E3C7, 0xE3C1E3C7, 0xE3C5E3C7, 0xE7C3E3C7, 0xE7C7E3C7, 0xE7C1E3C7, 0xE7C5E3C7,
    0xE1C3E3C7, 0xE1C7E3C7, 0xE1C1E3C7, 0xE1C5E3C7, 0xE5C3E3C7, 0xE5C7E3C7, 0xE5C1E3C7, 0xE5C5E3C7,
    0xE3C3E3C1, 0xE3C7E3C1, 0xE3C1E3C1, 0xE3C5E3C1, 0xE7C3E3C1, 0xE7C7E3C1, 0xE7C1E3C1, 0xE7C5E3C1,
    0xE1C3E3C1, 0xE1C7E3C1, 0xE1C1E3C1, 0xE1C5E3C1, 0xE5C3E3C1, 0xE5C7E3C1, 0xE5C1E3C1, 0xE5C5E3C1,
    0xE3C3E3C5, 0xE3C7E3C5, 0xE3C1E3C5, 0xE3C5E3C5, 0xE7C3E3C5, 0xE7C7E3C5, 0xE7C1E3C5, 0xE7C5E3C5,
    0xE1C3E3C5, 0xE1C7E3C5, 0xE1C1E3C5, 0xE1C5E3C5, 0xE5C3E3C5, 0xE5C7E3C5, 0xE5C1E3C5, 0xE5C5E3C5,
    0xE3C3E7C3, 0xE3C7E7C3, 0xE3C1E7C3, 0xE3C5E7C3, 0xE7C3E7C3, 0xE7C7E7C3, 0xE7C1E7C3, 0xE7C5E7C3,
    0xE1C3E7C3, 0xE1C7E7C3, 0xE1C1E7C3, 0xE1C5E7C3, 0xE5C3E7C3, 0xE5C7E7C3, 0xE5C1E7C3, 0xE5C5E7C3,
    0xE3C3E7C7, 0xE3C7E7C7, 0xE3C1E7C7, 0xE3C5E7C7, 0xE7C3E7C7, 0xE7C7E7C7, 0xE7C1E7C7, 0xE7C5E7C7,
    0xE1C3E7C7, 0xE1C7E7C7, 0xE1C1E7C7, 0xE1C5E7C7, 0xE5C3E7C7, 0xE5C7E7C7, 0xE5C1E7C7, 0xE5C5E7C7,
    0xE3C3E7C1, 0xE3C7E7C1, 0xE3C1E7C1, 0xE3C5E7C1, 0xE7C3E7C1, 0xE7C7E7C1, 0xE7C1E7C1, 0xE7C5E7C1,
    0xE1C3E7C1, 0xE1C7E7C1, 0xE1C1E7C1, 0xE1C5E7C1, 0xE5C3E7C1, 0xE5C7E7C1, 0xE5C1E7C1, 0xE5C5E7C1,
    0xE3C3E7C5, 0xE3C7E7C5, 0xE3C1E7C5, 0xE3C5E7C5, 0xE7C3E7C5, 0xE7C7E7C5, 0xE7C1E7C5, 0xE7C5E7C5,
    0xE1C3E7C5, 0xE1C7E7C5, 0xE1C1E7C5, 0xE1C5E7C5, 0xE5C3E7C5, 0xE5C7E7C5, 0xE5C1E7C5, 0xE5C5E7C5,
    0xE3C3E1C3, 0xE3C7E1C3, 0xE3C1E1C3, 0xE3C5E1C3, 0xE7C3E1C3, 0xE7C7E1C3, 0xE7C1E1C3, 0xE7C5E1C3,
    0xE1C3E1C3, 0xE1C7E1C3, 0xE1C1E1C3, 0xE1C5E1C3, 0xE5C3E1C3, 0xE5C7E1C3, 0xE5C1E1C3, 0xE5C5E1C3,
    0xE3C3E1C7, 0xE3C7E1C7, 0xE3C1E1C7, 0xE3C5E1C7, 0xE7C3E1C7, 0xE7C7E1C7, 0xE7C1E1C7, 0xE7C5E1C7,
    0xE1C3E1C7, 0xE1C7E1C7, 0xE1C1E1C7, 0xE1C5E1C7, 0xE5C3E1C7, 0xE5C7E1C7, 0xE5C1E1C7, 0xE5C5E1C7,
    0xE3C3E1C1, 0xE3C7E1C1, 0xE3C1E1C1, 0xE3C5E1C1, 0xE7C3E1C1, 0xE7C7E1C1, 0xE7C1E1C1, 0xE7C5E1C1,
    0xE1C3E1C1, 0xE1C7E1C1, 0xE1C1E1C1, 0xE1C5E1C1, 0xE5C3E1C1, 0xE5C7E1C1, 0xE5C1E1C1, 0xE5C5E1C1,
    0xE3C3E1C5, 0xE3C7E1C5, 0xE3C1E1C5, 0xE3C5E1C5, 0xE7C3E1C5, 0xE7C7E1C5, 0xE7C1E1C5, 0xE7C5E1C5,
    0xE1C3E1C5, 0xE1C7E1C5, 0xE1C1E1C5, 0xE1C5E1C5, 0xE5C3E1C5, 0xE5C7E1C5, 0xE5C1E1C5, 0xE5C5E1C5,
    0xE3C3E5C3, 0xE3C7E5C3, 0xE3C1E5C3, 0xE3C5E5C3, 0xE7C3E5C3, 0xE7C7E5C3, 0xE7C1E5C3, 0xE7C5E5C3,
    0xE1C3E5C3, 0xE1C7E5C3, 0xE1C1E5C3, 0xE1C5E5C3, 0xE5C3E5C3, 0xE5C7E5C3, 0xE5C1E5C3, 0xE5C5E5C3,
    0xE3C3E5C7, 0xE3C7E5C7, 0xE3C1E5C7, 0xE3C5E5C7, 0xE7C3E5C7, 0xE7C7E5C7, 0xE7C1E5C7, 0xE7C5E5C7,
    0xE1C3E5C7, 0xE1C7E5C7, 0xE1C1E5C7, 0xE1C5E5C7, 0xE5C3E5C7, 0xE5C7E5C7, 0xE5C1E5C7, 0xE5C5E5C7,
    0xE3C3E5C1, 0xE3C7E5C1, 0xE3C1E5C1, 0xE3C5E5C1, 0xE7C3E5C1, 0xE7C7E5C1, 0xE7C1E5C1, 0xE7C5E5C1,
    0xE1C3E5C1, 0xE1C7E5C1, 0xE1C1E5C1, 0xE1C5E5C1, 0xE5C3E5C1, 0xE5C7E5C1, 0xE5C1E5C1, 0xE5C5E5C1,
    0xE3C3E5C5, 0xE3C7E5C5, 0xE3C1E5C5, 0xE3C5E5C5, 0xE7C3E5C5, 0xE7C7E5C5, 0xE7C1E5C5, 0xE7C5E5C5,
    0xE1C3E5C5, 0xE1C7E5C5, 0xE1C1E5C5, 0xE1C5E5C5, 0xE5C3E5C5, 0xE5C7E5C5, 0xE5C1E5C5, 0xE5C5E5C5,
    // clang-format on
};

// 0x6B3660
static int dword_6B3660;

// 0x6B367C
static int _sf_ScreenWidth;

// 0x6B3680
static int dword_6B3680;

// 0x6B3684
static int _rm_FrameDropCount;

// 0x6B3688
static int _snd_buf;

// 0x6B3690
static STRUCT_6B3690 _io_mem_buf;

// 0x6B369C
static uint32_t _io_next_hdr;

// 0x6B36A0
static int dword_6B36A0;

// 0x6B36A4
static unsigned int dword_6B36A4;

// 0x6B36A8
static int _rm_FrameCount;

// 0x6B36AC
static int _sf_ScreenHeight;

// 0x6B36B0
static int dword_6B36B0;

// 0x6B36B8
static unsigned char _palette_entries1[768];

// 0x6B39B8
static MveMallocFunc* gMovieLibMallocProc;

// 0x6B39BC
static int (*_rm_ctl)();

// 0x6B39C0
static int _rm_dx;

// 0x6B39C4
static int _rm_dy;

// 0x6B39C8
static int _gSoundTimeBase;

// 0x6B39CC
static void* _io_handle;

// 0x6B39D0
static int _rm_len;

// 0x6B39D4
static MveFreeFunc* gMovieLibFreeProc;

// 0x6B39D8
static int _snd_comp;

// 0x6B39DC
static unsigned char* _rm_p;

// 0x6B39E0
static int dword_6B39E0[60];

// 0x6B3AD0
static int64_t _sync_wait_quanta;

// 0x6B3AD4
static int dword_6B3AD4;

// 0x6B3AD8
static int _rm_track_bit;

// 0x6B3ADC
static int64_t _sync_deadline_us;

// 0x6B3AE0
static MovieReadProc* gMovieLibReadProc;

// 0x6B3AE4
static int dword_6B3AE4;

// 0x6B3CEC
static int dword_6B3CEC;

// 0x6B3CF0
static int dword_6B3CF0;

// 0x6B3CF4
static int dword_6B3CF4;

// 0x6B3CF8
static int dword_6B3CF8;

// 0x6B3CFC
static int _mveBW;

// 0x6B3D00
static int dword_6B3D00;

// 0x6B3D04
static int dword_6B3D04;

// 0x6B3D08
static int dword_6B3D08;

// 0x6B3D0C
static unsigned char _pal_tbl[768];

// 0x6B400C
static unsigned char byte_6B400C;

// 0x6B400D
static unsigned char byte_6B400D;

// 0x6B400E
static int dword_6B400E;

// 0x6B4012
static int dword_6B4012;

// 0x6B4016
static unsigned char byte_6B4016;

// 0x6B4017
static int dword_6B4017;

// 0x6B401B
static int dword_6B401B;

// 0x6B401F
static int dword_6B401F;

// 0x6B4023
static int dword_6B4023;

// 0x6B4027
static int dword_6B4027;

// 0x6B402B
static int dword_6B402B;

// 0x6B402F
static int _mveBH;

// 0x6B4033
static unsigned char* gMovieDirectDrawSurfaceBuffer1;

// 0x6B4037
static unsigned char* gMovieDirectDrawSurfaceBuffer2;

// 0x6B403B
static int dword_6B403B;

// 0x6B403F
static int dword_6B403F;

static SDL_Surface* gMovieSdlSurface1;
static SDL_Surface* gMovieSdlSurface2;
static unsigned char* gMovieFrameMemory1;
static unsigned char* gMovieFrameMemory2;
// Sized from the configured stride in _nfConfig (motion-copy offsets reach
// about +/-128 rows), not a fixed constant.
static size_t gMovieFramePadding;
static size_t gMovieFrameBytes;
static bool gMovieConfigured;
static bool gMovieSurfacesLocked;
static int gMovieBlockWidth;
static int gMovieBlockHeight;
// Bounds of the chunk stream in the current record (excluding the trailing
// next-record header). Every chunk must lie inside [start, end).
static unsigned char* gMovieRecordStart;
static unsigned char* gMovieRecordEnd;
static bool _rm_ctl_abort;
static int gMveSoundBuffer = -1;
static unsigned int gMveBufferBytes;

// ---------------------------------------------------------------------------
// Control callback / timing helpers
// ---------------------------------------------------------------------------

static int64_t monotonicUs()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Poll the registered control callback. A non-zero return requests abort
// (the in-tree no-op callback returns 0, so 0 must mean "keep playing").
// Returns true when an abort has been requested.
static bool pollControl()
{
    if (_rm_ctl_abort) {
        return true;
    }
    if (_rm_ctl != NULL && _rm_ctl() != 0) {
        _rm_ctl_abort = true;
        return true;
    }
    return false;
}

// Sleep (never busy-spin) until `deadlineUs`, polling the control callback.
// Returns false if an abort was requested while waiting.
static bool waitUntilUs(int64_t deadlineUs)
{
    while (true) {
        int64_t remaining = deadlineUs - monotonicUs();
        if (remaining <= 0) {
            return true;
        }
        if (pollControl()) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(std::min<int64_t>(remaining, 1000)));
    }
}

// ---------------------------------------------------------------------------
// Public setup API
// ---------------------------------------------------------------------------

// 0x4F4800
void movieLibSetMemoryProcs(MveMallocFunc* mallocProc, MveFreeFunc* freeProc)
{
    gMovieLibMallocProc = mallocProc;
    gMovieLibFreeProc = freeProc;
}

// 0x4F4860
void movieLibSetReadProc(MovieReadProc* readProc)
{
    gMovieLibReadProc = readProc;
}

// 0x4F4890
static void _MVE_MemInit(STRUCT_6B3690* a1, unsigned int a2, void* a3)
{
    if (a1 == NULL || a3 == NULL) {
        return;
    }

    _MVE_MemFree(a1);

    a1->field_0 = a3;
    a1->field_4 = a2;
    a1->field_8 = 1;
    a1->freeProc = gMovieLibFreeProc;
}

// 0x4F48C0
static void _MVE_MemFree(STRUCT_6B3690* a1)
{
    if (a1 == NULL) {
        return;
    }
    if (a1->field_8 && a1->field_0 != NULL) {
        MveFreeFunc* freeProc = a1->freeProc != NULL ? a1->freeProc : gMovieLibFreeProc;
        if (freeProc != NULL) {
            freeProc(a1->field_0);
        }
        // If no free proc is available the allocation is leaked rather than
        // left dangling for a later read to reuse.
    }
    a1->field_0 = NULL;
    a1->field_4 = 0;
    a1->field_8 = 0;
    a1->freeProc = NULL;
}

// 0x4F4900
void movieLibSetVolume(int volume)
{
    gMovieLibVolume = clampInt(volume, 0, 128);

    if (gMveSoundBuffer != -1) {
        audioEngineSoundBufferSetVolume(gMveSoundBuffer, gMovieLibVolume);
    }
}

// 0x4F4920
void movieLibSetPan(int pan)
{
    gMovieLibPan = clampInt(pan, -10000, 10000);

    if (gMveSoundBuffer != -1) {
        audioEngineSoundBufferSetPan(gMveSoundBuffer, gMovieLibPan);
    }
}

// 0x4F4940
void _MVE_sfSVGA(int a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8, int a9)
{
    if (a1 <= 0 || a1 > 16384 || a2 <= 0 || a2 > 16384) {
        return;
    }
    _sf_ScreenWidth = a1;
    _sf_ScreenHeight = a2;
    dword_6B3AD4 = a1;
    dword_6B36B0 = a2;
    dword_6B3D04 = a3;
    dword_6B403F = a4;
    dword_6B3CF4 = a6;
    dword_6B400E = a5;
    dword_6B403B = a7;
    dword_6B3CF0 = static_cast<int>(clampInt(a6, -1000000, 1000000)) + clampInt(a5, -1000000, 1000000);
    dword_6B3D08 = a8;
    if (a7 != 0) {
        dword_6B4012 = a6 / a7;
    } else {
        dword_6B4012 = 1;
    }
    dword_6B3680 = a9;
}

// 0x4F49F0
void _MVE_sfCallbacks(MovieShowFrameProc* proc)
{
    _sf_ShowFrame = proc != NULL ? proc : _do_nothing_2;
}

// 0x4F4A00
static void _do_nothing_2(SDL_Surface* a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8, int a9)
{
    (void)a1;
    (void)a2;
    (void)a3;
    (void)a4;
    (void)a5;
    (void)a6;
    (void)a7;
    (void)a8;
    (void)a9;
}

// 0x4F4A10
void movieLibSetPaletteEntriesProc(void (*fn)(unsigned char*, int, int))
{
    _pal_SetPalette = fn;
}

// 0x4F4B90
void _MVE_rmCallbacks(int (*fn)())
{
    _rm_ctl = fn;
}

// 0x4F4BB0
void _sub_4F4BB(int a1)
{
    if (a1 == 3) {
        dword_51EBDC = 3;
    } else {
        dword_51EBDC = 4;
    }
}

// 0x4F4BD0
void _MVE_rmFrameCounts(int* a1, int* a2)
{
    if (a1 != NULL) {
        *a1 = _rm_FrameCount;
    }
    if (a2 != NULL) {
        *a2 = _rm_FrameDropCount;
    }
}

// ---------------------------------------------------------------------------
// Movie lifecycle
// ---------------------------------------------------------------------------

// 0x4F4BF0
int _MVE_rmPrepMovie(void* handle, int a2, int a3, char a4)
{
    // Preparing a movie ends any previous one and drops its video/sound/sync
    // state, so a second prep cannot decode into stale surfaces.
    if (_rm_active) {
        _MVE_rmEndMovie();
    }
    _syncRelease();
    _MVE_sndReset();
    _nfRelease();
    _rm_ctl_abort = false;
    _rm_p = NULL;
    _rm_len = 0;
    gMovieRecordStart = NULL;
    gMovieRecordEnd = NULL;
    _rm_FrameCount = 0;
    _rm_FrameDropCount = 0;
    memset(_pal_tbl, 0, sizeof(_pal_tbl));
    memset(_palette_entries1, 0, sizeof(_palette_entries1));

    if (handle == NULL || gMovieLibReadProc == NULL) {
        return -8;
    }
    // Track selects one bit of the 16-bit audio track mask.
    if (a4 < 0 || a4 > 15) {
        return -8;
    }

    _rm_dx = a2;
    _rm_dy = a3;
    _rm_track_bit = 1 << a4;

    if (!_ioReset(handle)) {
        _MVE_rmEndMovie();
        return -8;
    }

    _rm_p = _ioNextRecord();
    _rm_len = 0;

    if (!_rm_p) {
        _MVE_rmEndMovie();
        return -2;
    }

    _rm_active = 1;
    _rm_hold = 0;

    return 0;
}

// 0x4F4C90
static int _ioReset(void* handle)
{
    if (handle == NULL || gMovieLibReadProc == NULL) {
        return 0;
    }

    _io_handle = handle;

    // MVE header: 20-byte signature, then LE16 fields at 20/22/24 and the
    // first record header (LE32) at 26; 30 bytes in total.
    unsigned char* header = static_cast<unsigned char*>(_ioRead(30));
    if (header == NULL) {
        return 0;
    }

    if (memcmp(header, "Interplay MVE File\x1A\x00", 20) != 0) {
        return 0;
    }

    int field14 = static_cast<int16_t>(loadUInt16LE(header + 20));
    int field16 = static_cast<int16_t>(loadUInt16LE(header + 22));
    int field18 = static_cast<int16_t>(loadUInt16LE(header + 24));

    if (field14 != 26 || field16 != 256) {
        return 0;
    }
    // Original checksum: ~field16 - field18 == 0xFFFFEDCC (as signed 32-bit).
    if ((~field16 - field18) != -4660) {
        return 0;
    }

    _io_next_hdr = loadUInt32LE(header + 26);
    gMovieRecordStart = NULL;
    gMovieRecordEnd = NULL;

    return 1;
}

// Reads data from movie file.
//
// 0x4F4D00
static void* _ioRead(int size)
{
    // Largest legitimate read is a full record: 0xFFFF payload + 4-byte
    // trailing header. Anything larger is a caller/parser bug.
    if (size <= 0 || size > 0xFFFF + 4 || gMovieLibReadProc == NULL) {
        return NULL;
    }

    void* buf = _MVE_MemAlloc(&_io_mem_buf, static_cast<unsigned int>(size));
    if (buf == NULL) {
        return NULL;
    }

    if (!gMovieLibReadProc(_io_handle, buf, size)) {
        return NULL;
    }
    return buf;
}

// 0x4F4D40
static void* _MVE_MemAlloc(STRUCT_6B3690* a1, unsigned int a2)
{
    if (a1 == NULL || a2 == 0) {
        return NULL;
    }
    if (a1->field_0 != NULL && a1->field_4 >= a2) {
        return a1->field_0;
    }
    if (gMovieLibMallocProc == NULL) {
        return NULL;
    }
    // Keep the original +100 slack, but check the size arithmetic. The slack
    // is never relied on for bounds: record limits are tracked explicitly.
    if (a2 > 0xFFFFFFFFu - 100u) {
        return NULL;
    }
    unsigned int allocSize = a2 + 100;

    // Allocate before freeing the old buffer so a failure cannot leave a
    // dangling pointer/capacity pair behind.
    void* ptr = gMovieLibMallocProc(allocSize);
    if (ptr == NULL) {
        return NULL;
    }

    _MVE_MemInit(a1, allocSize, ptr);
    return a1->field_0;
}

// 0x4F4DA0
static unsigned char* _ioNextRecord()
{
    size_t payloadLen = _io_next_hdr & 0xFFFF;
    unsigned char* buf = static_cast<unsigned char*>(_ioRead(static_cast<int>(payloadLen + 4)));
    if (buf == NULL) {
        gMovieRecordStart = NULL;
        gMovieRecordEnd = NULL;
        return NULL;
    }

    _io_next_hdr = loadUInt32LE(buf + payloadLen);
    gMovieRecordStart = buf;
    gMovieRecordEnd = buf + payloadLen;

    return buf;
}

// 0x4F4E40
static int _syncWait()
{
    if (!_sync_active) {
        return 0;
    }
    if (monotonicUs() >= _sync_deadline_us) {
        _sync_deadline_us += _sync_wait_quanta;
        return 0;
    }
    bool reached = waitUntilUs(_sync_deadline_us);
    if (reached) {
        _sync_deadline_us += _sync_wait_quanta;
    }
    return 1;
}

// 0x4F4EC0
//
// Returns 0 when a frame was displayed, -1 at end-of-stream / abort / when
// no movie is active, and another negative code for a malformed stream.
// Every terminal result ends the movie, and a later call returns -1, so a
// caller that only checks for -1 still terminates.
int _MVE_rmStepMovie()
{
    if (!_rm_active) {
        return -1;
    }

    if (pollControl()) {
        _MVE_rmEndMovie();
        return -1;
    }

    if (_rm_hold) {
        _MVE_sndResume();
        _rm_hold = 0;
    }

    // Resume position must lie inside the current record.
    if (_rm_p == NULL || gMovieRecordStart == NULL || gMovieRecordEnd == NULL
        || _rm_p < gMovieRecordStart || _rm_p > gMovieRecordEnd
        || _rm_len < 0 || static_cast<size_t>(_rm_len) > static_cast<size_t>(gMovieRecordEnd - _rm_p)) {
        _MVE_rmEndMovie();
        return -2;
    }

    unsigned char* cursor = _rm_p + _rm_len;
    unsigned char* codeMap = NULL;
    unsigned char* codeMapEnd = NULL;
    unsigned char* savedChunk = NULL;
    int error = 0;
    // Bound the work one step can do on a stream that never displays a
    // frame or ends; legitimate frames use a handful of records.
    int chunksRemaining = 1000000;

    while (error == 0) {
        if (--chunksRemaining < 0) {
            error = -2;
            break;
        }
        if (pollControl()) {
            _MVE_rmEndMovie();
            return -1;
        }
        if (cursor < gMovieRecordStart || cursor > gMovieRecordEnd
            || static_cast<size_t>(gMovieRecordEnd - cursor) < 4) {
            error = -2;
            break;
        }

        uint32_t header = loadUInt32LE(cursor);
        size_t chunkLen = header & 0xFFFF;
        int chunkType = (header >> 16) & 0xFF;
        int chunkVersion = (header >> 24) & 0xFF;
        unsigned char* payload = cursor + 4;
        if (chunkLen > static_cast<size_t>(gMovieRecordEnd - payload)) {
            error = -2;
            break;
        }
        unsigned char* payloadEnd = payload + chunkLen;
        cursor = payloadEnd;

        switch (chunkType) {
        case 0:
            // End of stream.
            _MVE_rmEndMovie();
            return -1;
        case 1: {
            // Next record. Code map / saved chunk do not carry across.
            unsigned char* record = _ioNextRecord();
            if (record == NULL) {
                error = -2;
                break;
            }
            cursor = record;
            codeMap = NULL;
            codeMapEnd = NULL;
            savedChunk = NULL;
            continue;
        }
        case 2:
            if (chunkLen < 6 || !_syncInit(chunkField16(payload, 0), chunkField16(payload, 2))) {
                error = -3;
            }
            continue;
        case 3: {
            size_t minLen = chunkVersion >= 1 ? 10 : 8;
            if (chunkLen < minLen) {
                error = -4;
                continue;
            }
            int flags = chunkField16(payload, 1);
            int compressed = chunkVersion >= 1 ? ((flags & 0x04) >> 2) : 0;
            uint32_t bufferSize = chunkVersion >= 1
                ? loadUInt32LE(payload + 6)
                : loadUInt16LE(payload + 6);
            if (bufferSize > 0x7FFFFFFFu
                || !_MVE_sndConfigure(chunkField16(payload, 0), static_cast<int>(bufferSize),
                       flags & 0x01, chunkField16(payload, 2), (flags & 0x02) >> 1, compressed)) {
                error = -4;
            }
            continue;
        }
        case 4:
            // Initialize / synchronize audio buffers.
            _MVE_sndSync();
            continue;
        case 5: {
            size_t minLen = chunkVersion >= 2 ? 8 : (chunkVersion >= 1 ? 6 : 4);
            if (chunkLen < minLen) {
                error = -5;
                continue;
            }
            int blocksWide = chunkField16(payload, 0);
            int blocksHigh = chunkField16(payload, 1);
            int scale = chunkVersion >= 1 ? chunkField16(payload, 2) : 1;
            int highColour = chunkVersion >= 2 ? chunkField16(payload, 3) : 0;

            // Reject unsupported formats explicitly instead of asserting or
            // falling through to the 8-bit decoder with a doubled width.
            if (highColour != 0 || scale != 1
                || blocksWide < 1 || blocksWide > 255
                || blocksHigh < 1 || blocksHigh > 255) {
                error = -5;
                continue;
            }
            int widthPx = 8 * blocksWide;
            int heightPx = 8 * blocksHigh;
            int fitWidth = (4 * widthPx / dword_51EBDC) & ~15;
            int dx = _rm_dx < 0 ? 0 : _rm_dx;
            int dy = _rm_dy < 0 ? 0 : _rm_dy;
            if (_sf_ScreenWidth <= 0 || _sf_ScreenHeight <= 0
                || fitWidth + dx > _sf_ScreenWidth
                || heightPx + dy > _sf_ScreenHeight) {
                error = -6;
                continue;
            }
            if (!_nfConfig(blocksWide, blocksHigh, scale, highColour)) {
                error = -5;
            }
            continue;
        }
        case 7: {
            size_t minLen = chunkVersion >= 1 ? 6 : 4;
            if (chunkLen < minLen) {
                error = -6;
                continue;
            }
            int paletteStart = chunkField16(payload, 0);
            int paletteCount = chunkField16(payload, 1);
            int fieldFlag = chunkVersion >= 1 ? chunkField16(payload, 2) : 0;
            if (!paletteRangeValid(paletteStart, paletteCount)) {
                error = -7;
                continue;
            }

            ++_rm_FrameCount;

            if (paletteCount == 0 || savedChunk != NULL || dword_6B3680) {
                _SetPalette_1(paletteStart, paletteCount);
            } else {
                _SetPalette_(paletteStart, paletteCount);
            }

            if (savedChunk != NULL) {
                // A saved-position chunk (type 14) suppresses display, as
                // in the original code.
            } else if (!_sync_late || paletteCount != 0) {
                if (!_sfShowFrame(_rm_dx, _rm_dy, fieldFlag)) {
                    error = -6;
                    continue;
                }
            } else {
                _sync_FrameDropped = 1;
                ++_rm_FrameDropCount;
            }

            if (paletteCount != 0 && savedChunk == NULL && !dword_6B3680) {
                _SetPalette_1(paletteStart, paletteCount);
            }

            _rm_p = payload;
            _rm_len = static_cast<int>(chunkLen);
            return 0;
        }
        case 8:
        case 9: {
            if (chunkLen < 6) {
                error = -4;
                continue;
            }
            int trackMask = chunkField16(payload, 1);
            if (trackMask & _rm_track_bit) {
                unsigned char* src = chunkType == 8 ? payload + 6 : NULL;
                size_t srcAvail = chunkType == 8 ? chunkLen - 6 : 0;
                if (!_CallsSndBuff_Loc(src, srcAvail, chunkField16(payload, 2))) {
                    error = -4;
                }
            }
            continue;
        }
        case 10:
            // Ignored in the original implementation.
            continue;
        case 11:
            if (chunkLen < 12
                || !_palMakeSynthPalette(chunkField16(payload, 0), chunkField16(payload, 1),
                       chunkField16(payload, 2), chunkField16(payload, 3),
                       chunkField16(payload, 4), chunkField16(payload, 5))) {
                error = -7;
            }
            continue;
        case 12:
            if (chunkLen < 4
                || !_palLoadPalette(payload + 4, chunkLen - 4,
                       chunkField16(payload, 0), chunkField16(payload, 1))) {
                error = -7;
            }
            continue;
        case 14:
            savedChunk = payload;
            continue;
        case 15:
            codeMap = payload;
            codeMapEnd = payloadEnd;
            continue;
        case 17: {
            if (chunkVersion < 3 || chunkLen < 14) {
                error = -8;
                continue;
            }
            int blockX = chunkField16(payload, 2);
            int blockY = chunkField16(payload, 3);
            int blockW = chunkField16(payload, 4);
            int blockH = chunkField16(payload, 5);
            int swap = chunkField16(payload, 6) & 0x01;

            if (!gMovieConfigured || gMovieSdlSurface1 == NULL || gMovieSdlSurface2 == NULL
                || codeMap == NULL || dword_6B4027 != 0
                || blockW < 2 || (blockW & 1) != 0 || blockH < 1
                || blockX < 0 || blockY < 0
                || blockX > gMovieBlockWidth - blockW
                || blockY > gMovieBlockHeight - blockH) {
                error = -8;
                continue;
            }

            if (swap) {
                movieSwapSurfaces();
            }
            if (!movieLockSurfaces()) {
                error = -12;
                continue;
            }
            bool decoded = _nfPkDecomp(codeMap, codeMapEnd, payload + 14, payloadEnd,
                blockX, blockY, blockW, blockH);
            movieUnlockSurfaces();
            if (!decoded) {
                error = -8;
            }
            continue;
        }
        default:
            // Unknown chunk: skip its (bounds-checked) payload.
            continue;
        }
    }

    _MVE_rmEndMovie();
    return error != 0 ? error : -2;
}

// ---------------------------------------------------------------------------
// Synchronization (64-bit monotonic deadlines, sleeping waits)
// ---------------------------------------------------------------------------

// 0x4F54F0
static int _syncInit(int a1, int a2)
{
    if (a1 <= 0 || a2 <= 0) {
        return 0;
    }
    // Frame interval in microseconds; computed in 64-bit so the product of
    // two file-controlled 16-bit values cannot overflow.
    int64_t durationUs = static_cast<int64_t>(a1) * a2 + a2 / 2;
    if (durationUs < 100 || durationUs > 2000000) {
        return 0;
    }

    if (_sync_active && _sync_wait_quanta == durationUs) {
        return 1;
    }

    _syncWait();
    if (_rm_ctl_abort) {
        return 0;
    }

    _sync_wait_quanta = durationUs;
    _syncReset(durationUs);
    return 1;
}

// 0x4F5540
static void _syncReset(int64_t durationUs)
{
    _sync_active = 1;
    _sync_deadline_us = monotonicUs() + durationUs;
}

// 0x4F5570
static int _MVE_sndConfigure(int a1, int a2, int a3, int a4, int a5, int a6)
{
    (void)a1;
    // a3: stereo, a5: 16-bit samples, a6: compressed. Compressed MVE audio
    // decodes to 16-bit samples, so that combination is required.
    if ((a3 != 0 && a3 != 1) || (a5 != 0 && a5 != 1) || (a6 != 0 && a6 != 1)
        || (a6 != 0 && a5 == 0)
        || a2 <= 0 || a2 > 16 * 1024 * 1024
        || a4 < 1000 || a4 > 192000) {
        return 0;
    }

    int channels = a3 ? 2 : 1;
    int bitsPerSample = a5 ? 16 : 8;
    int frameSize = channels * (bitsPerSample / 8);
    int64_t bufferBytes = (static_cast<int64_t>(a2) + a2 / 2) & ~static_cast<int64_t>(3);
    bufferBytes -= bufferBytes % frameSize;
    if (bufferBytes < frameSize || bufferBytes > 64 * 1024 * 1024) {
        return 0;
    }

    _MVE_sndReset();

    int buffer = audioEngineCreateSoundBuffer(static_cast<unsigned int>(bufferBytes),
        bitsPerSample, channels, a4);
    if (buffer == -1) {
        _snd_comp = 0;
        dword_6B36A0 = 0;
        _snd_buf = 0;
        gMveBufferBytes = 0;
        return 0;
    }

    gMveSoundBuffer = buffer;
    _snd_comp = a3;
    dword_6B36A0 = a5;
    _snd_buf = a6;
    gMveBufferBytes = static_cast<unsigned int>(bufferBytes);
    dword_6B3AE4 = 0;
    dword_6B3660 = 0;
    dword_6B36A4 = 0;
    _gSoundTimeBase = 0;
    memset(dword_6B39E0, 0, sizeof(dword_6B39E0));

    audioEngineSoundBufferSetVolume(gMveSoundBuffer, gMovieLibVolume);
    audioEngineSoundBufferSetPan(gMveSoundBuffer, gMovieLibPan);

    return 1;
}

// 0x4F56F0
static void _MVE_sndReset()
{
    if (gMveSoundBuffer != -1) {
        audioEngineSoundBufferStop(gMveSoundBuffer);
        audioEngineSoundBufferRelease(gMveSoundBuffer);
        gMveSoundBuffer = -1;
    }
    gMveBufferBytes = 0;
    dword_6B36A4 = 0;
    dword_6B3AE4 = 0;
    dword_6B3660 = 0;
}

static int64_t ringMod(int64_t value, int64_t modulus)
{
    int64_t result = value % modulus;
    return result < 0 ? result + modulus : result;
}

// 0x4F5720
static void _MVE_sndSync()
{
    _sync_late = _syncWaitLevel(-_sync_wait_quanta / 4) > _sync_wait_quanta / 2
        && !_sync_FrameDropped;
    _sync_FrameDropped = 0;

    if (gMveSoundBuffer == -1 || gMveBufferBytes == 0) {
        return;
    }
    if (dword_6B3660 < 0 || dword_6B3660 > 59 || dword_6B3AE4 < 0 || dword_6B3AE4 > 59) {
        dword_6B3660 = 0;
        dword_6B3AE4 = 0;
    }

    const int64_t bufferBytes = gMveBufferBytes;
    bool waited = false;
    // Never hang waiting for a play cursor that cannot advance (paused or
    // inactive device): give up after a bounded wait and stop the buffer so
    // the next sync takes the not-playing path.
    int64_t timeoutUs = monotonicUs() + 2000000;

    while (true) {
        if (pollControl()) {
            return;
        }
        if (monotonicUs() > timeoutUs) {
            audioEngineSoundBufferStop(gMveSoundBuffer);
            break;
        }

        unsigned int status = 0;
        unsigned int playCursorRaw = 0;
        unsigned int writeCursorRaw = 0;
        if (!audioEngineSoundBufferGetStatus(gMveSoundBuffer, &status)
            || !audioEngineSoundBufferGetCurrentPosition(gMveSoundBuffer, &playCursorRaw, &writeCursorRaw)) {
            return;
        }
        if (playCursorRaw > gMveBufferBytes || dword_6B36A4 >= gMveBufferBytes) {
            return;
        }
        int64_t playCursor = playCursorRaw;
        int64_t writeCursor = dword_6B36A4;
        int64_t ringValue = ringMod(dword_6B39E0[dword_6B3660], bufferBytes);

        int64_t v1 = ringMod(bufferBytes + ringValue - _gSoundTimeBase, bufferBytes);
        bool v2;
        if (playCursor <= writeCursor) {
            v2 = !(v1 < playCursor || v1 >= writeCursor);
        } else {
            v2 = !(v1 < playCursor && v1 >= writeCursor);
        }

        if (!v2 || !(status & AUDIO_ENGINE_SOUND_BUFFER_STATUS_PLAYING)) {
            if (waited) {
                _syncReset(_sync_wait_quanta + _sync_wait_quanta / 4);
            }

            if (!(status & AUDIO_ENGINE_SOUND_BUFFER_STATUS_PLAYING)) {
                int64_t v4 = ringMod(bufferBytes + ringValue, bufferBytes);
                bool v5;
                if (writeCursor >= playCursor) {
                    v5 = v4 >= playCursor && v4 < writeCursor;
                } else {
                    v5 = v4 >= playCursor || v4 < writeCursor;
                }
                if (v5) {
                    if (!audioEngineSoundBufferSetCurrentPosition(gMveSoundBuffer,
                            static_cast<unsigned int>(v4))) {
                        return;
                    }
                    if (!audioEngineSoundBufferPlay(gMveSoundBuffer, 1)) {
                        return;
                    }
                }
                break;
            }

            int64_t v6 = ringMod(bufferBytes + _gSoundTimeBase + ringValue, bufferBytes);
            int64_t v7 = writeCursor - playCursor;
            if (v7 < 0) {
                v7 += bufferBytes;
            }
            int64_t v8 = bufferBytes - v7 - 1;
            if (bufferBytes / 2 < v8) {
                v8 = bufferBytes / 2;
            }
            int64_t v9 = ringMod(bufferBytes + playCursor - v8, bufferBytes);
            bool v10;
            if (writeCursor >= v9) {
                v10 = !(v6 < v9 || v6 >= writeCursor);
            } else {
                v10 = v6 >= v9 || v6 < writeCursor;
            }
            if (!v10) {
                audioEngineSoundBufferStop(gMveSoundBuffer);
            }
            break;
        }

        waited = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    if (dword_6B3660 != dword_6B3AE4) {
        dword_6B3660 = dword_6B3660 == 59 ? 0 : dword_6B3660 + 1;
    }
}

// 0x4F59B0
static int _syncWaitLevel(int64_t offsetUs)
{
    if (!_sync_active) {
        return 0;
    }
    int64_t levelUs = _sync_deadline_us + offsetUs;
    waitUntilUs(levelUs);
    int64_t result = monotonicUs() - levelUs;
    _sync_deadline_us += _sync_wait_quanta;
    if (result < 0) {
        result = 0;
    }
    if (result > 0x7FFFFFFF) {
        result = 0x7FFFFFFF;
    }
    return static_cast<int>(result);
}

// ---------------------------------------------------------------------------
// Movie audio data
// ---------------------------------------------------------------------------

// 0x4F5A00
//
// Queues `a2` output bytes. `srcAvail` is the number of source bytes actually
// present in the chunk; a declared length that needs more is malformed.
// Returns false only for malformed data / inconsistent lock results; audio
// that cannot be queued right now (no buffer, ring full, lock failure) is
// dropped, as in the original code.
static bool _CallsSndBuff_Loc(unsigned char* a1, size_t srcAvail, int a2)
{
    if (a2 < 0) {
        return false;
    }
    _gSoundTimeBase = a2;

    size_t needed;
    if (a1 == NULL) {
        needed = 0;
    } else if (!_snd_buf) {
        needed = static_cast<size_t>(a2);
    } else if (!_snd_comp) {
        if (a2 < 2 || (a2 & 1) != 0) {
            return false;
        }
        needed = 2 + static_cast<size_t>(a2 - 2) / 2;
    } else {
        if (a2 < 4 || (a2 & 3) != 0) {
            return false;
        }
        needed = 4 + static_cast<size_t>(a2 - 4) / 2;
    }
    if (srcAvail < needed) {
        return false;
    }
    if (a2 == 0) {
        return true;
    }

    int frameSize = (dword_6B36A0 ? 2 : 1) * (_snd_comp ? 2 : 1);
    if (a2 % frameSize != 0) {
        return false;
    }
    if (gMveSoundBuffer == -1 || gMveBufferBytes == 0) {
        return true;
    }
    if (static_cast<unsigned int>(a2) > gMveBufferBytes) {
        return false;
    }
    if (dword_6B3660 < 0 || dword_6B3660 > 59 || dword_6B3AE4 < 0 || dword_6B3AE4 > 59) {
        dword_6B3660 = 0;
        dword_6B3AE4 = 0;
    }

    int ringLimit = dword_6B3660 != 0 ? dword_6B3660 : 60;
    if (dword_6B3AE4 - ringLimit == -1) {
        return true;
    }

    // Decode into a bounce buffer first: a circular-buffer wrap can leave a
    // first segment smaller than the compressed header, and the destination
    // segments may be unaligned. Neither matters when copying out of here.
    std::vector<unsigned char> bounce(static_cast<size_t>(a2));
    if (!_MVE_sndAdd(bounce.data(), a1, srcAvail, a2)) {
        return false;
    }

    unsigned int playCursor = 0;
    unsigned int writeCursorRaw = 0;
    if (!audioEngineSoundBufferGetCurrentPosition(gMveSoundBuffer, &playCursor, &writeCursorRaw)) {
        return true;
    }
    if (dword_6B36A4 >= gMveBufferBytes) {
        dword_6B36A4 = 0;
    }
    unsigned int writeCursor = dword_6B36A4;

    void* audioPtr1 = NULL;
    void* audioPtr2 = NULL;
    unsigned int audioBytes1 = 0;
    unsigned int audioBytes2 = 0;
    if (!audioEngineSoundBufferLock(gMveSoundBuffer, writeCursor,
            static_cast<unsigned int>(a2), &audioPtr1, &audioBytes1,
            &audioPtr2, &audioBytes2, 0)) {
        return true;
    }

    bool segmentsValid = audioBytes1 <= static_cast<unsigned int>(a2)
        && audioBytes2 == static_cast<unsigned int>(a2) - audioBytes1
        && (audioBytes1 == 0 || audioPtr1 != NULL)
        && (audioBytes2 == 0 || audioPtr2 != NULL);
    if (segmentsValid) {
        if (audioBytes1 != 0) {
            memcpy(audioPtr1, bounce.data(), audioBytes1);
        }
        if (audioBytes2 != 0) {
            memcpy(audioPtr2, bounce.data() + audioBytes1, audioBytes2);
        }
    }
    audioEngineSoundBufferUnlock(gMveSoundBuffer, audioPtr1, audioBytes1, audioPtr2, audioBytes2);
    if (!segmentsValid) {
        return false;
    }

    dword_6B36A4 = static_cast<unsigned int>(
        (static_cast<uint64_t>(writeCursor) + static_cast<unsigned int>(a2)) % gMveBufferBytes);
    dword_6B39E0[dword_6B3AE4] = static_cast<int>(writeCursor);
    dword_6B3AE4 = dword_6B3AE4 == 59 ? 0 : dword_6B3AE4 + 1;
    return true;
}

// 0x4F5B70
static bool _MVE_sndAdd(unsigned char* dest, unsigned char* src, size_t srcAvail, int outBytes)
{
    if (dest == NULL || outBytes < 0) {
        return false;
    }
    if (outBytes == 0) {
        return true;
    }
    if (src == NULL) {
        memset(dest, dword_6B36A0 < 1 ? 0x80 : 0, static_cast<size_t>(outBytes));
        return true;
    }

    if (!_snd_buf) {
        if (srcAvail < static_cast<size_t>(outBytes)) {
            return false;
        }
        memcpy(dest, src, static_cast<size_t>(outBytes));
        return true;
    }

    if (!_snd_comp) {
        if (outBytes < 2 || (outBytes & 1) != 0
            || srcAvail < 2 + static_cast<size_t>(outBytes - 2) / 2) {
            return false;
        }
        uint16_t initial = loadUInt16LE(src);
        storeUInt16LE(dest, initial);
        _MVE_sndDecompM16(dest + 2, src + 2, (outBytes - 2) / 2, initial);
        return true;
    }

    if (outBytes < 4 || (outBytes & 3) != 0
        || srcAvail < 4 + static_cast<size_t>(outBytes - 4) / 2) {
        return false;
    }
    uint32_t initial = loadUInt32LE(src);
    storeUInt32LE(dest, initial);
    _MVE_sndDecompS16(dest + 4, src + 4, (outBytes - 4) / 4, static_cast<int>(initial));
    return true;
}

// 0x4F5CA0
static void _MVE_sndResume()
{
    if (gMveSoundBuffer != -1) {
        audioEngineSoundBufferPlay(gMveSoundBuffer, 1);
    }
}

// ---------------------------------------------------------------------------
// Video configuration and surfaces
// ---------------------------------------------------------------------------

// 0x4F5CB0
//
// Transactional: the new surfaces are built first and only replace the old
// ones on success, so a failure cannot leave a half-installed configuration.
// High-colour (a4) and scaled (a3 != 1) formats have no decoder and are
// rejected explicitly.
static int _nfConfig(int a1, int a2, int a3, int a4)
{
    if (a4 != 0 || a3 != 1 || a1 < 1 || a1 > 255 || a2 < 1 || a2 > 255) {
        return 0;
    }
    int width = 8 * a1;
    int height = 8 * a2;
    size_t frameBytes = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (frameBytes > 16 * 1024 * 1024) {
        return 0;
    }
    // Motion-copy offsets reach about +/-128 rows; pad both sides of the
    // frame by that much (plus a block) at the actual stride. The memory is
    // zeroed so copies that reference outside the frame are deterministic.
    size_t padding = static_cast<size_t>(128) * static_cast<size_t>(width) + 256;
    size_t allocBytes = frameBytes + 2 * padding;

    unsigned char* memory1 = static_cast<unsigned char*>(calloc(1, allocBytes));
    if (memory1 == NULL) {
        return 0;
    }
    SDL_Surface* surface1 = SDL_CreateRGBSurfaceFrom(memory1 + padding,
        width, height, 8, width, 0, 0, 0, 0);
    if (surface1 == NULL) {
        free(memory1);
        return 0;
    }
    unsigned char* memory2 = static_cast<unsigned char*>(calloc(1, allocBytes));
    if (memory2 == NULL) {
        SDL_FreeSurface(surface1);
        free(memory1);
        return 0;
    }
    SDL_Surface* surface2 = SDL_CreateRGBSurfaceFrom(memory2 + padding,
        width, height, 8, width, 0, 0, 0, 0);
    if (surface2 == NULL) {
        SDL_FreeSurface(surface1);
        free(memory1);
        free(memory2);
        return 0;
    }

    _nfRelease();

    gMovieFrameMemory1 = memory1;
    gMovieFrameMemory2 = memory2;
    gMovieSdlSurface1 = surface1;
    gMovieSdlSurface2 = surface2;
    gMovieFramePadding = padding;
    gMovieFrameBytes = frameBytes;
    gMovieBlockWidth = a1;
    gMovieBlockHeight = a2;
    gMovieConfigured = true;

    byte_6B400D = static_cast<unsigned char>(a1);
    byte_6B400C = static_cast<unsigned char>(a2);
    byte_6B4016 = static_cast<unsigned char>(a3);
    _mveBW = width;
    _mveBH = height;
    dword_6B4027 = 0;
    dword_6B402B = width - 8;
    dword_6B3D00 = 8 * width;
    dword_6B3CEC = 7 * width;
    dword_6B401B = 0;
    dword_6B401F = 0;
    dword_6B4017 = width;
    dword_6B4023 = height;
    gMovieDirectDrawSurfaceBuffer1 = NULL;
    gMovieDirectDrawSurfaceBuffer2 = NULL;

    _nfPkConfig();
    return 1;
}

// 0x4F5E60
//
// All-or-nothing: both surfaces must exist and lock, and the locked pixels
// must be the frame memory we allocated (expected pitch/dimensions), or
// nothing is left locked.
static bool movieLockSurfaces()
{
    if (gMovieSurfacesLocked) {
        return true;
    }
    if (!gMovieConfigured || gMovieSdlSurface1 == NULL || gMovieSdlSurface2 == NULL
        || gMovieFrameMemory1 == NULL || gMovieFrameMemory2 == NULL) {
        return false;
    }
    if (SDL_LockSurface(gMovieSdlSurface1) != 0) {
        return false;
    }
    if (SDL_LockSurface(gMovieSdlSurface2) != 0) {
        SDL_UnlockSurface(gMovieSdlSurface1);
        return false;
    }

    unsigned char* buffer1 = static_cast<unsigned char*>(gMovieSdlSurface1->pixels);
    unsigned char* buffer2 = static_cast<unsigned char*>(gMovieSdlSurface2->pixels);
    bool valid = buffer1 != NULL && buffer2 != NULL
        && gMovieSdlSurface1->pitch == _mveBW && gMovieSdlSurface2->pitch == _mveBW
        && gMovieSdlSurface1->w == _mveBW && gMovieSdlSurface2->w == _mveBW
        && gMovieSdlSurface1->h == _mveBH && gMovieSdlSurface2->h == _mveBH
        && (buffer1 == gMovieFrameMemory1 + gMovieFramePadding
            || buffer1 == gMovieFrameMemory2 + gMovieFramePadding)
        && (buffer2 == gMovieFrameMemory1 + gMovieFramePadding
            || buffer2 == gMovieFrameMemory2 + gMovieFramePadding)
        && buffer1 != buffer2;
    if (!valid) {
        SDL_UnlockSurface(gMovieSdlSurface2);
        SDL_UnlockSurface(gMovieSdlSurface1);
        return false;
    }

    gMovieDirectDrawSurfaceBuffer1 = buffer1;
    gMovieDirectDrawSurfaceBuffer2 = buffer2;
    gMovieSurfacesLocked = true;
    return true;
}

// 0x4F5EF0
static void movieUnlockSurfaces()
{
    if (!gMovieSurfacesLocked) {
        return;
    }
    gMovieSurfacesLocked = false;
    if (gMovieSdlSurface2 != NULL) {
        SDL_UnlockSurface(gMovieSdlSurface2);
    }
    if (gMovieSdlSurface1 != NULL) {
        SDL_UnlockSurface(gMovieSdlSurface1);
    }
    gMovieDirectDrawSurfaceBuffer1 = NULL;
    gMovieDirectDrawSurfaceBuffer2 = NULL;
}

// 0x4F5F20
static void movieSwapSurfaces()
{
    if (gMovieSurfacesLocked) {
        return;
    }
    SDL_Surface* tmpSurface = gMovieSdlSurface2;
    gMovieSdlSurface2 = gMovieSdlSurface1;
    gMovieSdlSurface1 = tmpSurface;
    unsigned char* tmpMemory = gMovieFrameMemory2;
    gMovieFrameMemory2 = gMovieFrameMemory1;
    gMovieFrameMemory1 = tmpMemory;
}

// 0x4F5F40
static bool _sfShowFrame(int a1, int a2, int a3)
{
    // Field display (a3) was never implemented; report it as unsupported
    // instead of silently dropping every frame.
    if (a3 != 0 || !gMovieConfigured || gMovieSdlSurface1 == NULL
        || _mveBW <= 0 || _mveBH <= 0
        || (dword_51EBDC != 3 && dword_51EBDC != 4)) {
        return false;
    }

    int64_t rawWidth = 4LL * _mveBW / dword_51EBDC - 12;
    int v4 = rawWidth <= 0 ? _mveBW : static_cast<int>((rawWidth & ~static_cast<int64_t>(15)) + 12);
    dword_6B3CF8 = _mveBW - dword_51EBDC * (v4 >> 2);

    int v3 = a1;
    if (a1 < 0) {
        v3 = (_sf_ScreenWidth - v4) >> 1;
    }

    int v5 = a2;
    if (a2 < 0) {
        v5 = (_sf_ScreenHeight - _mveBH) >> 1;
    }

    int v7 = v3 & ~3;
    if (dword_51EBDC == 4) {
        _sf_ShowFrame(gMovieSdlSurface1, _mveBW, _mveBH, dword_6B401B, dword_6B401F, dword_6B4017, dword_6B4023, v7, v5);
    } else {
        _sf_ShowFrame(gMovieSdlSurface1, _mveBW, _mveBH, 0, dword_6B401F, v4, dword_6B4023, v7, v5);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Palette
// ---------------------------------------------------------------------------

// 0x4F6090
static void _SetPalette_1(int a1, int a2)
{
    if (!dword_6B4027 && _pal_SetPalette != NULL && paletteRangeValid(a1, a2)) {
        _pal_SetPalette(_pal_tbl, a1, a2);
    }
}

// 0x4F60C0
static void _SetPalette_(int a1, int a2)
{
    if (!dword_6B4027 && _pal_SetPalette != NULL && paletteRangeValid(a1, a2)) {
        _pal_SetPalette(_palette_entries1, a1, a2);
    }
}

// 0x4F60F0
//
// Two gradients. Only the final step of each outer loop is observable (every
// step rewrites the same entries), so this computes that directly; a step
// count of 1 yields 0 instead of dividing by zero.
static bool _palMakeSynthPalette(int a1, int a2, int a3, int a4, int a5, int a6)
{
    if (a2 < 1 || a5 < 1
        || !paletteRangeValid(a1, a3) || a3 < 1
        || !paletteRangeValid(a4, a6) || a6 < 1) {
        return false;
    }

    int red = a2 > 1 ? 63 : 0;
    for (int j = 0; j < a3; j++) {
        int blue = a3 > 1 ? 5 * ((63 * j) / (a3 - 1)) / 8 : 0;
        _pal_tbl[3 * a1 + 3 * j] = static_cast<unsigned char>(red);
        _pal_tbl[3 * a1 + 3 * j + 1] = 0;
        _pal_tbl[3 * a1 + 3 * j + 2] = static_cast<unsigned char>(blue);
    }

    int green = a5 > 1 ? 63 : 0;
    for (int j = 0; j < a6; j++) {
        int blue = a6 > 1 ? 5 * ((63 * j) / (a6 - 1)) / 8 : 0;
        _pal_tbl[3 * a4 + 3 * j] = 0;
        _pal_tbl[3 * a4 + 3 * j + 1] = static_cast<unsigned char>(green);
        // The original code wrote this blue component at a1 instead of a4.
        _pal_tbl[3 * a4 + 3 * j + 2] = static_cast<unsigned char>(blue);
    }
    return true;
}

// 0x4F6210
static bool _palLoadPalette(unsigned char* palette, size_t paletteAvail, int a2, int a3)
{
    if (palette == NULL || !paletteRangeValid(a2, a3)
        || paletteAvail < static_cast<size_t>(3 * a3)) {
        return false;
    }
    memcpy(_pal_tbl + 3 * a2, palette, static_cast<size_t>(3 * a3));
    return true;
}

// ---------------------------------------------------------------------------
// Teardown
// ---------------------------------------------------------------------------

// 0x4F6240
void _MVE_rmEndMovie()
{
    if (_rm_active && !_rm_ctl_abort) {
        _syncWait();
    }
    _syncRelease();
    _MVE_sndReset();
    _rm_active = 0;
    _rm_hold = 0;
    _rm_p = NULL;
    _rm_len = 0;
    gMovieRecordStart = NULL;
    gMovieRecordEnd = NULL;
}

// 0x4F6270
static void _syncRelease()
{
    _sync_active = 0;
    _sync_late = 0;
    _sync_FrameDropped = 0;
}

// 0x4F6350
void _MVE_ReleaseMem()
{
    _MVE_rmEndMovie();
    _ioRelease();
    _nfRelease();
}

// 0x4F6370
static void _ioRelease()
{
    _MVE_MemFree(&_io_mem_buf);
    _io_handle = NULL;
    gMovieRecordStart = NULL;
    gMovieRecordEnd = NULL;
    _rm_p = NULL;
    _rm_len = 0;
}

// 0x4F6390
static void _nfRelease()
{
    movieUnlockSurfaces();
    if (gMovieSdlSurface1 != NULL) {
        SDL_FreeSurface(gMovieSdlSurface1);
        gMovieSdlSurface1 = NULL;
    }
    if (gMovieSdlSurface2 != NULL) {
        SDL_FreeSurface(gMovieSdlSurface2);
        gMovieSdlSurface2 = NULL;
    }
    if (gMovieFrameMemory1 != NULL) {
        free(gMovieFrameMemory1);
        gMovieFrameMemory1 = NULL;
    }
    if (gMovieFrameMemory2 != NULL) {
        free(gMovieFrameMemory2);
        gMovieFrameMemory2 = NULL;
    }
    gMovieDirectDrawSurfaceBuffer1 = NULL;
    gMovieDirectDrawSurfaceBuffer2 = NULL;
    gMovieConfigured = false;
    gMovieBlockWidth = 0;
    gMovieBlockHeight = 0;
    gMovieFrameBytes = 0;
    gMovieFramePadding = 0;
    _mveBW = 0;
    _mveBH = 0;
    dword_6B4027 = 0;
}

// ---------------------------------------------------------------------------
// Compressed audio decompression (destinations are byte buffers; sample
// stores go through LE helpers so alignment never matters)
// ---------------------------------------------------------------------------

// 0x4F697C
static int _MVE_sndDecompM16(unsigned char* a1, const unsigned char* a2, int a3, int a4)
{
    uint16_t result = static_cast<uint16_t>(a4);
    for (int i = 0; i < a3; i++) {
        result = static_cast<uint16_t>(result + word_51EBE0[a2[i]]);
        storeUInt16LE(a1 + 2 * i, result);
    }
    return result;
}

// 0x4F69AD
static int _MVE_sndDecompS16(unsigned char* a1, const unsigned char* a2, int a3, int a4)
{
    uint16_t left = static_cast<uint16_t>(a4 & 0xFFFF);
    uint16_t right = static_cast<uint16_t>((a4 >> 16) & 0xFFFF);
    for (int i = 0; i < a3; i++) {
        left = static_cast<uint16_t>(left + word_51EBE0[a2[2 * i]]);
        storeUInt16LE(a1 + 4 * i, left);
        right = static_cast<uint16_t>(right + word_51EBE0[a2[2 * i + 1]]);
        storeUInt16LE(a1 + 4 * i + 2, right);
    }
    return static_cast<int>((static_cast<uint32_t>(right) << 16) | left);
}

// 0x4F731D
static void _nfPkConfig()
{
    int* ptr = dword_51F018;
    int v2 = 0;
    for (int i = 0; i < 128; i++) {
        *ptr++ = v2;
        v2 += _mveBW;
    }
    int v4 = -128 * _mveBW;
    for (int i = 0; i < 128; i++) {
        *ptr++ = v4;
        v4 += _mveBW;
    }
}

// 0x4F7359
//
// a1/a1End bound the code map, a2/a2End bound the video data. Every block
// checks its destination rectangle against the configured frame and the
// data bytes its opcode consumes before touching either, so a truncated or
// inconsistent stream fails cleanly (false) instead of running off the end
// of a buffer. Partially decoded frames are discarded by ending the movie.
static bool _nfPkDecomp(unsigned char* a1, unsigned char* a1End, unsigned char* a2, unsigned char* a2End, int a3, int a4, int a5, int a6)
{
    int v49;
    unsigned char* dest;
    int v8;
    int v7;
    int i;
    int j;
    int byte;
    unsigned int value1;
    unsigned int value2;
    int var_10;
    unsigned char map1[512] = {};
    unsigned int map2[256] = {};
    int var_8;
    unsigned int* dest_ptr;
    unsigned int nibbles[2];

    if (a1 == NULL || a1End == NULL || a1End < a1
        || a2 == NULL || a2End == NULL || a2End < a2
        || !gMovieConfigured || !gMovieSurfacesLocked
        || gMovieDirectDrawSurfaceBuffer1 == NULL
        || gMovieDirectDrawSurfaceBuffer2 == NULL
        || byte_6B4016 != 1
        || a5 < 2 || (a5 & 1) != 0 || a6 < 1
        || a3 < 0 || a4 < 0
        || a3 > gMovieBlockWidth - a5
        || a4 > gMovieBlockHeight - a6) {
        return false;
    }

    dword_6B401B = 8 * a3;
    dword_6B4017 = 8 * a5;
    dword_6B401F = 8 * a4;
    dword_6B4023 = 8 * a6;

    var_8 = dword_6B3D00 - dword_6B4017;
    var_10 = dword_6B3CEC - 8;
    dest = gMovieDirectDrawSurfaceBuffer1 + dword_6B401B + _mveBW * dword_6B401F;

    while (a6--) {
        v49 = a5 >> 1;
        while (v49--) {
            if (a1 >= a1End) {
                return false;
            }
            v8 = *a1++;
            nibbles[0] = v8 & 0xF;
            nibbles[1] = v8 >> 4;
            for (j = 0; j < 2; j++) {
                v7 = nibbles[j];

                // The whole 8x8 block must lie inside the frame. This also
                // bounds the skip opcode and any geometry inconsistency.
                {
                    ptrdiff_t destOffset = dest - gMovieDirectDrawSurfaceBuffer1;
                    if (destOffset < 0
                        || static_cast<size_t>(destOffset) >= gMovieFrameBytes
                        || (destOffset & 3) != 0
                        || destOffset % _mveBW + 8 > _mveBW
                        || destOffset / _mveBW + 8 > _mveBH) {
                        return false;
                    }
                }

                // Data bytes this opcode consumes. Discriminator bytes are
                // checked before they are read.
                {
                    size_t avail = static_cast<size_t>(a2End - a2);
                    size_t need = 0;
                    switch (v7) {
                    case 2:
                    case 3:
                    case 4:
                    case 14:
                        need = 1;
                        break;
                    case 5:
                    case 15:
                        need = 2;
                        break;
                    case 7:
                        if (avail < 2) return false;
                        need = a2[0] > a2[1] ? 4 : 10;
                        break;
                    case 8:
                        if (avail < 2) return false;
                        need = a2[0] > a2[1] ? 12 : 16;
                        break;
                    case 9:
                        if (avail < 4) return false;
                        need = a2[0] > a2[1] ? 12 : (a2[2] > a2[3] ? 8 : 20);
                        break;
                    case 10:
                        if (avail < 2) return false;
                        need = a2[0] > a2[1] ? 24 : 32;
                        break;
                    case 11:
                        need = 64;
                        break;
                    case 12:
                        need = 16;
                        break;
                    case 13:
                        need = 4;
                        break;
                    default:
                        need = 0;
                        break;
                    }
                    if (avail < need) {
                        return false;
                    }
                }

                switch (v7) {
                case 1:
                    dest += 8;
                    break;
                case 0:
                case 2:
                case 3:
                case 4:
                case 5: {
                    // Motion copy: source is the same block position in
                    // the current (opcodes 2/3) or previous (0/4/5) frame,
                    // displaced by the decoded offset. Form the source
                    // pointer in its own allocation and bounds-check every
                    // row against that allocation including its padding.
                    bool copyFromPrev = false;
                    int motionOffset = 0;
                    switch (v7) {
                    case 0:
                        copyFromPrev = true;
                        break;
                    case 2:
                    case 3: {
                        byte = *a2++;
                        uint16_t offset = word_51F618[byte];
                        if (v7 == 3) {
                            // Negate each byte (as the original code did).
                            offset = static_cast<uint16_t>(((256 - (offset & 0xFF)) & 0xFF)
                                | (((256 - (offset >> 8)) & 0xFF) << 8));
                        }
                        motionOffset = getOffset(offset);
                        break;
                    }
                    case 4:
                    case 5: {
                        uint16_t offset;
                        if (v7 == 4) {
                            byte = *a2++;
                            offset = word_51F418[byte];
                        } else {
                            offset = loadUInt16LE(a2);
                            a2 += 2;
                        }
                        copyFromPrev = true;
                        motionOffset = getOffset(offset);
                        break;
                    }
                    default:
                        break;
                    }

                    value2 = _mveBW;

                    {
                        unsigned char* srcBase = copyFromPrev
                            ? gMovieDirectDrawSurfaceBuffer2
                            : gMovieDirectDrawSurfaceBuffer1;
                        int64_t srcOffset = static_cast<int64_t>(dest - gMovieDirectDrawSurfaceBuffer1)
                            + motionOffset;
                        int64_t lowBound = -static_cast<int64_t>(gMovieFramePadding);
                        int64_t highBound = static_cast<int64_t>(gMovieFrameBytes + gMovieFramePadding);
                        for (i = 0; i < 8; ++i) {
                            int64_t rowOffset = srcOffset + static_cast<int64_t>(i) * _mveBW;
                            if (rowOffset < lowBound || rowOffset + 8 > highBound) {
                                return false;
                            }
                            // Forward byte copy, matching the original
                            // overlapping-copy behaviour without memcpy UB.
                            unsigned char* srcRow = srcBase + rowOffset;
                            for (int k = 0; k < 8; k++) {
                                dest[k] = srcRow[k];
                            }
                            dest += value2;
                        }
                    }

                    dest -= value2;

                    dest -= var_10;

                    break;
                }
                case 6: {
                    // Skip multiple block pairs. Preserve the original
                    // dest/counter movement, but refuse to skip past the
                    // remaining rows of the decode rectangle.
                    unsigned int skipPairs = nibbles[0] + 2;
                    while (skipPairs-- != 0) {
                        if (v49 < 0 || a6 < 0 || (v49 == 0 && a6 == 0)) {
                            return false;
                        }
                        dest += 16;
                        if (v49-- != 0) {
                            continue;
                        }
                        dest += var_8;
                        a6--;
                        v49 = (a5 >> 1) - 1;
                    }
                    break;
                }
                case 7:
                    if (a2[0] > a2[1]) {
                        // 7/1
                        for (i = 0; i < 2; i++) {
                            value1 = _$$R0053[a2[2 + i] & 0xF];
                            map1[i * 8] = value1 & 0xFF;
                            map1[i * 8 + 1] = (value1 >> 8) & 0xFF;
                            map1[i * 8 + 2] = (value1 >> 16) & 0xFF;
                            map1[i * 8 + 3] = (value1 >> 24) & 0xFF;

                            value1 = _$$R0053[a2[2 + i] >> 4];
                            map1[i * 8 + 4] = value1 & 0xFF;
                            map1[i * 8 + 5] = (value1 >> 8) & 0xFF;
                            map1[i * 8 + 6] = (value1 >> 16) & 0xFF;
                            map1[i * 8 + 7] = (value1 >> 24) & 0xFF;
                        }

                        map2[0xC1] = (a2[1] << 8) | a2[1]; // cx
                        map2[0xC3] = (a2[0] << 8) | a2[0]; // bx

                        value2 = _mveBW;

                        for (i = 0; i < 4; i++) {
                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[i * 4]] << 16) | (map2[map1[i * 4 + 1]]);

                            dest_ptr = (unsigned int*)(dest + value2);
                            dest_ptr[0] = (map2[map1[i * 4]] << 16) | (map2[map1[i * 4 + 1]]);

                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[1] = (map2[map1[i * 4 + 2]] << 16) | (map2[map1[i * 4 + 3]]);

                            dest_ptr = (unsigned int*)(dest + value2);
                            dest_ptr[1] = (map2[map1[i * 4 + 2]] << 16) | (map2[map1[i * 4 + 3]]);

                            dest += value2 * 2;
                        }

                        dest -= value2;

                        a2 += 4;
                        dest -= var_10;
                    } else {
                        // 7/2
                        // VERIFIED
                        for (i = 0; i < 8; i++) {
                            value1 = _$$R0004[a2[2 + i]];
                            map1[i * 4] = value1 & 0xFF;
                            map1[i * 4 + 1] = (value1 >> 8) & 0xFF;
                            map1[i * 4 + 2] = (value1 >> 16) & 0xFF;
                            map1[i * 4 + 3] = (value1 >> 24) & 0xFF;
                        }

                        map2[0xC1] = (a2[1] << 8) | a2[0]; // cx
                        map2[0xC3] = (a2[0] << 8) | a2[0]; // bx
                        map2[0xC2] = (a2[0] << 8) | a2[1]; // dx
                        map2[0xC5] = (a2[1] << 8) | a2[1]; // bp

                        value2 = _mveBW;

                        for (i = 0; i < 8; i++) {
                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[i * 4]] << 16) | map2[map1[i * 4 + 1]];
                            dest_ptr[1] = (map2[map1[i * 4 + 2]] << 16) | map2[map1[i * 4 + 3]];

                            dest += value2;
                        }

                        dest -= value2;

                        a2 += 10;
                        dest -= var_10;
                    }

                    break;
                case 8:
                    if (a2[0] > a2[1]) {
                        if (a2[6] > a2[7]) {
                            // 8/1
                            for (i = 0; i < 4; i++) {
                                value1 = _$$R0004[a2[2 + i]];
                                map1[i * 4] = value1 & 0xFF;
                                map1[i * 4 + 1] = (value1 >> 8) & 0xFF;
                                map1[i * 4 + 2] = (value1 >> 16) & 0xFF;
                                map1[i * 4 + 3] = (value1 >> 24) & 0xFF;
                            }

                            for (i = 0; i < 4; i++) {
                                value1 = _$$R0004[a2[8 + i]];
                                map1[16 + i * 4] = value1 & 0xFF;
                                map1[16 + i * 4 + 1] = (value1 >> 8) & 0xFF;
                                map1[16 + i * 4 + 2] = (value1 >> 16) & 0xFF;
                                map1[16 + i * 4 + 3] = (value1 >> 24) & 0xFF;
                            }

                            value2 = _mveBW;

                            map2[0xC1] = (a2[1] << 8) | a2[0]; // cx
                            map2[0xC3] = (a2[0] << 8) | a2[0]; // bx
                            map2[0xC2] = (a2[0] << 8) | a2[1]; // dx
                            map2[0xC5] = (a2[1] << 8) | a2[1]; // bp

                            for (i = 0; i < 4; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 4]] << 16) | map2[map1[i * 4 + 1]];
                                dest_ptr[1] = (map2[map1[i * 4 + 2]] << 16) | map2[map1[i * 4 + 3]];

                                dest += value2;
                            }

                            map2[0xC1] = (a2[6 + 1] << 8) | a2[6 + 0]; // cx
                            map2[0xC3] = (a2[6 + 0] << 8) | a2[6 + 0]; // bx
                            map2[0xC2] = (a2[6 + 0] << 8) | a2[6 + 1]; // dx
                            map2[0xC5] = (a2[6 + 1] << 8) | a2[6 + 1]; // bp

                            for (i = 0; i < 4; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[16 + i * 4]] << 16) | map2[map1[16 + i * 4 + 1]];
                                dest_ptr[1] = (map2[map1[16 + i * 4 + 2]] << 16) | map2[map1[16 + i * 4 + 3]];

                                dest += value2;
                            }

                            dest -= value2;

                            a2 += 12;
                            dest -= var_10;
                        } else {
                            // 8/2
                            for (i = 0; i < 4; i++) {
                                value1 = _$$R0004[a2[2 + i]];
                                map1[i * 4] = value1 & 0xFF;
                                map1[i * 4 + 1] = (value1 >> 8) & 0xFF;
                                map1[i * 4 + 2] = (value1 >> 16) & 0xFF;
                                map1[i * 4 + 3] = (value1 >> 24) & 0xFF;
                            }

                            for (i = 0; i < 4; i++) {
                                value1 = _$$R0004[a2[8 + i]];
                                map1[16 + i * 4] = value1 & 0xFF;
                                map1[16 + i * 4 + 1] = (value1 >> 8) & 0xFF;
                                map1[16 + i * 4 + 2] = (value1 >> 16) & 0xFF;
                                map1[16 + i * 4 + 3] = (value1 >> 24) & 0xFF;
                            }

                            value2 = _mveBW;

                            map2[0xC1] = (a2[1] << 8) | a2[0]; // cx
                            map2[0xC3] = (a2[0] << 8) | a2[0]; // bx
                            map2[0xC2] = (a2[0] << 8) | a2[1]; // dx
                            map2[0xC5] = (a2[1] << 8) | a2[1]; // bp

                            for (i = 0; i < 4; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 4]] << 16) | map2[map1[i * 4 + 1]];
                                dest += value2;

                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 4 + 2]] << 16) | map2[map1[i * 4 + 3]];
                                dest += value2;
                            }

                            dest -= value2 * 8 - 4;

                            map2[0xC1] = (a2[6 + 1] << 8) | a2[6 + 0]; // cx
                            map2[0xC3] = (a2[6 + 0] << 8) | a2[6 + 0]; // bx
                            map2[0xC2] = (a2[6 + 0] << 8) | a2[6 + 1]; // dx
                            map2[0xC5] = (a2[6 + 1] << 8) | a2[6 + 1]; // bp

                            for (i = 0; i < 4; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[16 + i * 4]] << 16) | map2[map1[16 + i * 4 + 1]];
                                dest += value2;

                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[16 + i * 4 + 2]] << 16) | map2[map1[16 + i * 4 + 3]];
                                dest += value2;
                            }

                            dest -= value2;

                            a2 += 12;
                            dest -= 4;
                            dest -= var_10;
                        }
                    } else {
                        // 8/3
                        // VERIFIED
                        for (i = 0; i < 2; i++) {
                            value1 = _$$R0004[a2[2 + i]];
                            map1[i * 4] = value1 & 0xFF;
                            map1[i * 4 + 1] = (value1 >> 8) & 0xFF;
                            map1[i * 4 + 2] = (value1 >> 16) & 0xFF;
                            map1[i * 4 + 3] = (value1 >> 24) & 0xFF;
                        }

                        for (i = 0; i < 2; i++) {
                            value1 = _$$R0004[a2[6 + i]];
                            map1[8 + i * 4] = value1 & 0xFF;
                            map1[8 + i * 4 + 1] = (value1 >> 8) & 0xFF;
                            map1[8 + i * 4 + 2] = (value1 >> 16) & 0xFF;
                            map1[8 + i * 4 + 3] = (value1 >> 24) & 0xFF;
                        }

                        for (i = 0; i < 2; i++) {
                            value1 = _$$R0004[a2[10 + i]];
                            map1[16 + i * 4] = value1 & 0xFF;
                            map1[16 + i * 4 + 1] = (value1 >> 8) & 0xFF;
                            map1[16 + i * 4 + 2] = (value1 >> 16) & 0xFF;
                            map1[16 + i * 4 + 3] = (value1 >> 24) & 0xFF;
                        }

                        for (i = 0; i < 2; i++) {
                            value1 = _$$R0004[a2[14 + i]];
                            map1[24 + i * 4] = value1 & 0xFF;
                            map1[24 + i * 4 + 1] = (value1 >> 8) & 0xFF;
                            map1[24 + i * 4 + 2] = (value1 >> 16) & 0xFF;
                            map1[24 + i * 4 + 3] = (value1 >> 24) & 0xFF;
                        }

                        value2 = _mveBW;

                        map2[0xC1] = (a2[1] << 8) | a2[0]; // cx
                        map2[0xC3] = (a2[0] << 8) | a2[0]; // bx
                        map2[0xC2] = (a2[0] << 8) | a2[1]; // dx
                        map2[0xC5] = (a2[1] << 8) | a2[1]; // bp

                        for (i = 0; i < 2; i++) {
                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[i * 4]] << 16) | map2[map1[i * 4 + 1]];
                            dest += value2;

                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[i * 4 + 2]] << 16) | map2[map1[i * 4 + 3]];
                            dest += value2;
                        }

                        map2[0xC1] = (a2[4 + 1] << 8) | a2[4 + 0]; // cx
                        map2[0xC3] = (a2[4 + 0] << 8) | a2[4 + 0]; // bx
                        map2[0xC2] = (a2[4 + 0] << 8) | a2[4 + 1]; // dx
                        map2[0xC5] = (a2[4 + 1] << 8) | a2[4 + 1]; // bp

                        for (i = 0; i < 2; i++) {
                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[8 + i * 4]] << 16) | map2[map1[8 + i * 4 + 1]];
                            dest += value2;

                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[8 + i * 4 + 2]] << 16) | map2[map1[8 + i * 4 + 3]];
                            dest += value2;
                        }

                        dest -= value2 * 8 - 4;

                        map2[0xC1] = (a2[8 + 1] << 8) | a2[8 + 0]; // cx
                        map2[0xC3] = (a2[8 + 0] << 8) | a2[8 + 0]; // bx
                        map2[0xC2] = (a2[8 + 0] << 8) | a2[8 + 1]; // dx
                        map2[0xC5] = (a2[8 + 1] << 8) | a2[8 + 1]; // bp

                        for (i = 0; i < 2; i++) {
                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[16 + i * 4]] << 16) | map2[map1[16 + i * 4 + 1]];
                            dest += value2;

                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[16 + i * 4 + 2]] << 16) | map2[map1[16 + i * 4 + 3]];
                            dest += value2;
                        }

                        map2[0xC1] = (a2[12 + 1] << 8) | a2[12 + 0]; // cx
                        map2[0xC3] = (a2[12 + 0] << 8) | a2[12 + 0]; // bx
                        map2[0xC2] = (a2[12 + 0] << 8) | a2[12 + 1]; // dx
                        map2[0xC5] = (a2[12 + 1] << 8) | a2[12 + 1]; // bp

                        for (i = 0; i < 2; i++) {
                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[24 + i * 4]] << 16) | map2[map1[24 + i * 4 + 1]];
                            dest += value2;

                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[24 + i * 4 + 2]] << 16) | map2[map1[24 + i * 4 + 3]];
                            dest += value2;
                        }

                        dest -= value2;

                        a2 += 16;
                        dest -= 4;
                        dest -= var_10;
                    }

                    break;
                case 9:
                    if (a2[0] > a2[1]) {
                        if (a2[2] > a2[3]) {
                            // 9/1
                            // VERIFIED
                            for (i = 0; i < 8; i++) {
                                value1 = _$$R0063[a2[4 + i]];
                                map1[i * 4] = value1 & 0xFF;
                                map1[i * 4 + 1] = (value1 >> 8) & 0xFF;
                                map1[i * 4 + 2] = (value1 >> 16) & 0xFF;
                                map1[i * 4 + 3] = (value1 >> 24) & 0xFF;
                            }

                            map2[0xC1] = a2[2]; // mov al, cl
                            map2[0xC3] = a2[0]; // mov al, bl
                            map2[0xC5] = a2[3]; // mov al, ch
                            map2[0xC7] = a2[1]; // mov al, bh
                            map2[0xE1] = a2[2]; // mov ah, cl
                            map2[0xE3] = a2[0]; // mov ah, bl
                            map2[0xE5] = a2[3]; // mov ah, ch
                            map2[0xE7] = a2[1]; // mov ah, bh

                            value2 = _mveBW;

                            for (i = 0; i < 4; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 8]] << 16) | (map2[map1[i * 8 + 1]] << 24) | (map2[map1[i * 8 + 2]]) | (map2[map1[i * 8 + 3]] << 8);
                                dest_ptr[1] = (map2[map1[i * 8 + 4]] << 16) | (map2[map1[i * 8 + 5]] << 24) | (map2[map1[i * 8 + 6]]) | (map2[map1[i * 8 + 7]] << 8);

                                dest_ptr = (unsigned int*)(dest + value2);
                                dest_ptr[0] = (map2[map1[i * 8]] << 16) | (map2[map1[i * 8 + 1]] << 24) | (map2[map1[i * 8 + 2]]) | (map2[map1[i * 8 + 3]] << 8);
                                dest_ptr[1] = (map2[map1[i * 8 + 4]] << 16) | (map2[map1[i * 8 + 5]] << 24) | (map2[map1[i * 8 + 6]]) | (map2[map1[i * 8 + 7]] << 8);

                                dest += value2 * 2;
                            }

                            dest -= value2;

                            a2 += 12;
                            dest -= var_10;
                        } else {
                            // 9/2
                            // VERIFIED
                            for (i = 0; i < 8; i++) {
                                value1 = _$$R0063[a2[4 + i]];
                                map1[i * 4 + 3] = value1 & 0xFF;
                                map1[i * 4 + 2] = (value1 >> 8) & 0xFF;
                                map1[i * 4 + 1] = (value1 >> 16) & 0xFF;
                                map1[i * 4] = (value1 >> 24) & 0xFF;
                            }

                            map2[0xC1] = a2[2]; // mov al, cl
                            map2[0xC3] = a2[0]; // mov al, bl
                            map2[0xC5] = a2[3]; // mov al, ch
                            map2[0xC7] = a2[1]; // mov al, bh
                            map2[0xE1] = a2[2]; // mov ah, cl
                            map2[0xE3] = a2[0]; // mov ah, bl
                            map2[0xE5] = a2[3]; // mov ah, ch
                            map2[0xE7] = a2[1]; // mov ah, bh

                            value2 = _mveBW;

                            for (i = 0; i < 8; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 4]] << 24) | (map2[map1[i * 4 + 0]] << 16) | (map2[map1[i * 4 + 1]] << 8) | (map2[map1[i * 4 + 1]]);
                                dest_ptr[1] = (map2[map1[i * 4 + 2]] << 24) | (map2[map1[i * 4 + 2]] << 16) | (map2[map1[i * 4 + 3]] << 8) | (map2[map1[i * 4 + 3]]);

                                dest += value2;
                            }

                            dest -= value2;

                            a2 += 12;
                            dest -= var_10;
                        }
                    } else {
                        if (a2[2] > a2[3]) {
                            // 9/3
                            // VERIFIED
                            for (i = 0; i < 4; i++) {
                                value1 = _$$R0063[a2[4 + i]];
                                map1[i * 4 + 3] = value1 & 0xFF;
                                map1[i * 4 + 2] = (value1 >> 8) & 0xFF;
                                map1[i * 4 + 1] = (value1 >> 16) & 0xFF;
                                map1[i * 4] = (value1 >> 24) & 0xFF;
                            }

                            map2[0xC1] = a2[2]; // mov al, cl
                            map2[0xC3] = a2[0]; // mov al, bl
                            map2[0xC5] = a2[3]; // mov al, ch
                            map2[0xC7] = a2[1]; // mov al, bh
                            map2[0xE1] = a2[2]; // mov ah, cl
                            map2[0xE3] = a2[0]; // mov ah, bl
                            map2[0xE5] = a2[3]; // mov ah, ch
                            map2[0xE7] = a2[1]; // mov ah, bh

                            value2 = _mveBW;

                            for (i = 0; i < 4; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 4 + 0]] << 24) | (map2[map1[i * 4 + 0]] << 16) | (map2[map1[i * 4 + 1]] << 8) | (map2[map1[i * 4 + 1]]);
                                dest_ptr[1] = (map2[map1[i * 4 + 2]] << 24) | (map2[map1[i * 4 + 2]] << 16) | (map2[map1[i * 4 + 3]] << 8) | (map2[map1[i * 4 + 3]]);

                                dest += value2;

                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 4 + 0]] << 24) | (map2[map1[i * 4 + 0]] << 16) | (map2[map1[i * 4 + 1]] << 8) | (map2[map1[i * 4 + 1]]);
                                dest_ptr[1] = (map2[map1[i * 4 + 2]] << 24) | (map2[map1[i * 4 + 2]] << 16) | (map2[map1[i * 4 + 3]] << 8) | (map2[map1[i * 4 + 3]]);

                                dest += value2;
                            }

                            dest -= value2;

                            a2 += 8;
                            dest -= var_10;
                        } else {
                            // 9/4
                            // VERIFIED
                            for (i = 0; i < 16; i++) {
                                value1 = _$$R0063[a2[4 + i]];
                                map1[i * 4] = value1 & 0xFF;
                                map1[i * 4 + 1] = (value1 >> 8) & 0xFF;
                                map1[i * 4 + 2] = (value1 >> 16) & 0xFF;
                                map1[i * 4 + 3] = (value1 >> 24) & 0xFF;
                            }

                            map2[0xC1] = a2[2]; // mov al, cl
                            map2[0xC3] = a2[0]; // mov al, bl
                            map2[0xC5] = a2[3]; // mov al, ch
                            map2[0xC7] = a2[1]; // mov al, bh
                            map2[0xE1] = a2[2]; // mov ah, cl
                            map2[0xE3] = a2[0]; // mov ah, bl
                            map2[0xE5] = a2[3]; // mov ah, ch
                            map2[0xE7] = a2[1]; // mov ah, bh

                            value2 = _mveBW;

                            for (i = 0; i < 8; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 8 + 0]] << 16) | (map2[map1[i * 8 + 1]] << 24) | (map2[map1[i * 8 + 2]]) | (map2[map1[i * 8 + 3]] << 8);
                                dest_ptr[1] = (map2[map1[i * 8 + 4]] << 16) | (map2[map1[i * 8 + 5]] << 24) | (map2[map1[i * 8 + 6]]) | (map2[map1[i * 8 + 7]] << 8);
                                dest += value2;
                            }

                            dest -= value2;

                            a2 += 20;
                            dest -= var_10;
                        }
                    }
                    break;
                case 10:
                    if (a2[0] > a2[1]) {
                        if (a2[12] > a2[13]) {
                            // 10/1
                            // VERIFIED
                            for (i = 0; i < 8; i++) {
                                value1 = _$$R0063[a2[4 + i]];
                                map1[i * 4] = value1 & 0xFF;
                                map1[i * 4 + 1] = (value1 >> 8) & 0xFF;
                                map1[i * 4 + 2] = (value1 >> 16) & 0xFF;
                                map1[i * 4 + 3] = (value1 >> 24) & 0xFF;
                            }

                            for (i = 0; i < 8; i++) {
                                value1 = _$$R0063[a2[16 + i]];
                                map1[32 + i * 4] = value1 & 0xFF;
                                map1[32 + i * 4 + 1] = (value1 >> 8) & 0xFF;
                                map1[32 + i * 4 + 2] = (value1 >> 16) & 0xFF;
                                map1[32 + i * 4 + 3] = (value1 >> 24) & 0xFF;
                            }

                            value2 = _mveBW;

                            map2[0xC1] = a2[2]; // mov al, cl
                            map2[0xC3] = a2[0]; // mov al, bl
                            map2[0xC5] = a2[3]; // mov al, ch
                            map2[0xC7] = a2[1]; // mov al, bh
                            map2[0xE1] = a2[2]; // mov ah, cl
                            map2[0xE3] = a2[0]; // mov ah, bl
                            map2[0xE5] = a2[3]; // mov ah, ch
                            map2[0xE7] = a2[1]; // mov ah, bh

                            for (i = 0; i < 4; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 8 + 0]] << 16) | (map2[map1[i * 8 + 1]] << 24) | (map2[map1[i * 8 + 2]]) | (map2[map1[i * 8 + 3]] << 8);
                                dest_ptr[1] = (map2[map1[i * 8 + 4]] << 16) | (map2[map1[i * 8 + 5]] << 24) | (map2[map1[i * 8 + 6]]) | (map2[map1[i * 8 + 7]] << 8);
                                dest += value2;
                            }

                            map2[0xC1] = a2[0x0C + 2]; // mov al, cl
                            map2[0xC3] = a2[0x0C + 0]; // mov al, bl
                            map2[0xC5] = a2[0x0C + 3]; // mov al, ch
                            map2[0xC7] = a2[0x0C + 1]; // mov al, bh
                            map2[0xE1] = a2[0x0C + 2]; // mov ah, cl
                            map2[0xE3] = a2[0x0C + 0]; // mov ah, bl
                            map2[0xE5] = a2[0x0C + 3]; // mov ah, ch
                            map2[0xE7] = a2[0x0C + 1]; // mov ah, bh

                            for (i = 0; i < 4; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[32 + i * 8 + 0]] << 16) | (map2[map1[32 + i * 8 + 1]] << 24) | (map2[map1[32 + i * 8 + 2]]) | (map2[map1[32 + i * 8 + 3]] << 8);
                                dest_ptr[1] = (map2[map1[32 + i * 8 + 4]] << 16) | (map2[map1[32 + i * 8 + 5]] << 24) | (map2[map1[32 + i * 8 + 6]]) | (map2[map1[32 + i * 8 + 7]] << 8);
                                dest += value2;
                            }

                            dest -= value2;

                            a2 += 24;
                            dest -= var_10;
                        } else {
                            // 10/2
                            // VERIFIED
                            for (i = 0; i < 8; i++) {
                                value1 = _$$R0063[a2[4 + i]];
                                map1[i * 4] = value1 & 0xFF;
                                map1[i * 4 + 1] = (value1 >> 8) & 0xFF;
                                map1[i * 4 + 2] = (value1 >> 16) & 0xFF;
                                map1[i * 4 + 3] = (value1 >> 24) & 0xFF;
                            }

                            for (i = 0; i < 8; i++) {
                                value1 = _$$R0063[a2[16 + i]];
                                map1[32 + i * 4] = value1 & 0xFF;
                                map1[32 + i * 4 + 1] = (value1 >> 8) & 0xFF;
                                map1[32 + i * 4 + 2] = (value1 >> 16) & 0xFF;
                                map1[32 + i * 4 + 3] = (value1 >> 24) & 0xFF;
                            }

                            value2 = _mveBW;

                            map2[0xC1] = a2[2]; // mov al, cl
                            map2[0xC3] = a2[0]; // mov al, bl
                            map2[0xC5] = a2[3]; // mov al, ch
                            map2[0xC7] = a2[1]; // mov al, bh
                            map2[0xE1] = a2[2]; // mov ah, cl
                            map2[0xE3] = a2[0]; // mov ah, bl
                            map2[0xE5] = a2[3]; // mov ah, ch
                            map2[0xE7] = a2[1]; // mov ah, bh

                            for (i = 0; i < 4; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 8 + 0]] << 16) | (map2[map1[i * 8 + 1]] << 24) | (map2[map1[i * 8 + 2]]) | (map2[map1[i * 8 + 3]] << 8);
                                dest += value2;

                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[i * 8 + 4]] << 16) | (map2[map1[i * 8 + 5]] << 24) | (map2[map1[i * 8 + 6]]) | (map2[map1[i * 8 + 7]] << 8);
                                dest += value2;
                            }

                            dest -= value2 * 8 - 4;

                            map2[0xC1] = a2[0x0C + 2]; // mov al, cl
                            map2[0xC3] = a2[0x0C + 0]; // mov al, bl
                            map2[0xC5] = a2[0x0C + 3]; // mov al, ch
                            map2[0xC7] = a2[0x0C + 1]; // mov al, bh
                            map2[0xE1] = a2[0x0C + 2]; // mov ah, cl
                            map2[0xE3] = a2[0x0C + 0]; // mov ah, bl
                            map2[0xE5] = a2[0x0C + 3]; // mov ah, ch
                            map2[0xE7] = a2[0x0C + 1]; // mov ah, bh

                            for (i = 0; i < 4; i++) {
                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[32 + i * 8 + 0]] << 16) | (map2[map1[32 + i * 8 + 1]] << 24) | (map2[map1[32 + i * 8 + 2]]) | (map2[map1[32 + i * 8 + 3]] << 8);
                                dest += value2;

                                dest_ptr = (unsigned int*)dest;
                                dest_ptr[0] = (map2[map1[32 + i * 8 + 4]] << 16) | (map2[map1[32 + i * 8 + 5]] << 24) | (map2[map1[32 + i * 8 + 6]]) | (map2[map1[32 + i * 8 + 7]] << 8);
                                dest += value2;
                            }

                            dest -= value2;

                            a2 += 24;
                            dest -= 4;
                            dest -= var_10;
                        }
                    } else {
                        // 10/3
                        // VERIFIED
                        for (i = 0; i < 4; i++) {
                            value1 = _$$R0063[a2[4 + i]];
                            map1[i * 4] = value1 & 0xFF;
                            map1[i * 4 + 1] = (value1 >> 8) & 0xFF;
                            map1[i * 4 + 2] = (value1 >> 16) & 0xFF;
                            map1[i * 4 + 3] = (value1 >> 24) & 0xFF;
                        }

                        for (i = 0; i < 4; i++) {
                            value1 = _$$R0063[a2[12 + i]];
                            map1[16 + i * 4] = value1 & 0xFF;
                            map1[16 + i * 4 + 1] = (value1 >> 8) & 0xFF;
                            map1[16 + i * 4 + 2] = (value1 >> 16) & 0xFF;
                            map1[16 + i * 4 + 3] = (value1 >> 24) & 0xFF;
                        }

                        for (i = 0; i < 4; i++) {
                            value1 = _$$R0063[a2[20 + i]];
                            map1[32 + i * 4] = value1 & 0xFF;
                            map1[32 + i * 4 + 1] = (value1 >> 8) & 0xFF;
                            map1[32 + i * 4 + 2] = (value1 >> 16) & 0xFF;
                            map1[32 + i * 4 + 3] = (value1 >> 24) & 0xFF;
                        }

                        for (i = 0; i < 4; i++) {
                            value1 = _$$R0063[a2[28 + i]];
                            map1[48 + i * 4] = value1 & 0xFF;
                            map1[48 + i * 4 + 1] = (value1 >> 8) & 0xFF;
                            map1[48 + i * 4 + 2] = (value1 >> 16) & 0xFF;
                            map1[48 + i * 4 + 3] = (value1 >> 24) & 0xFF;
                        }

                        value2 = _mveBW;

                        map2[0xC1] = a2[2]; // mov al, cl
                        map2[0xC3] = a2[0]; // mov al, bl
                        map2[0xC5] = a2[3]; // mov al, ch
                        map2[0xC7] = a2[1]; // mov al, bh
                        map2[0xE1] = a2[2]; // mov ah, cl
                        map2[0xE3] = a2[0]; // mov ah, bl
                        map2[0xE5] = a2[3]; // mov ah, ch
                        map2[0xE7] = a2[1]; // mov ah, bh

                        for (i = 0; i < 2; i++) {
                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[i * 8 + 0]] << 16) | (map2[map1[i * 8 + 1]] << 24) | (map2[map1[i * 8 + 2]]) | (map2[map1[i * 8 + 3]] << 8);
                            dest += value2;

                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[i * 8 + 4]] << 16) | (map2[map1[i * 8 + 5]] << 24) | (map2[map1[i * 8 + 6]]) | (map2[map1[i * 8 + 7]] << 8);
                            dest += value2;
                        }

                        map2[0xC1] = a2[0x08 + 2]; // mov al, cl
                        map2[0xC3] = a2[0x08 + 0]; // mov al, bl
                        map2[0xC5] = a2[0x08 + 3]; // mov al, ch
                        map2[0xC7] = a2[0x08 + 1]; // mov al, bh
                        map2[0xE1] = a2[0x08 + 2]; // mov ah, cl
                        map2[0xE3] = a2[0x08 + 0]; // mov ah, bl
                        map2[0xE5] = a2[0x08 + 3]; // mov ah, ch
                        map2[0xE7] = a2[0x08 + 1]; // mov ah, bh

                        for (i = 0; i < 2; i++) {
                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[16 + i * 8 + 0]] << 16) | (map2[map1[16 + i * 8 + 1]] << 24) | (map2[map1[16 + i * 8 + 2]]) | (map2[map1[16 + i * 8 + 3]] << 8);
                            dest += value2;

                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[16 + i * 8 + 4]] << 16) | (map2[map1[16 + i * 8 + 5]] << 24) | (map2[map1[16 + i * 8 + 6]]) | (map2[map1[16 + i * 8 + 7]] << 8);
                            dest += value2;
                        }

                        dest -= value2 * 8 - 4;

                        map2[0xC1] = a2[0x10 + 2]; // mov al, cl
                        map2[0xC3] = a2[0x10 + 0]; // mov al, bl
                        map2[0xC5] = a2[0x10 + 3]; // mov al, ch
                        map2[0xC7] = a2[0x10 + 1]; // mov al, bh
                        map2[0xE1] = a2[0x10 + 2]; // mov ah, cl
                        map2[0xE3] = a2[0x10 + 0]; // mov ah, bl
                        map2[0xE5] = a2[0x10 + 3]; // mov ah, ch
                        map2[0xE7] = a2[0x10 + 1]; // mov ah, bh

                        for (i = 0; i < 2; i++) {
                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[32 + i * 8 + 0]] << 16) | (map2[map1[32 + i * 8 + 1]] << 24) | (map2[map1[32 + i * 8 + 2]]) | (map2[map1[32 + i * 8 + 3]] << 8);
                            dest += value2;

                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[32 + i * 8 + 4]] << 16) | (map2[map1[32 + i * 8 + 5]] << 24) | (map2[map1[32 + i * 8 + 6]]) | (map2[map1[32 + i * 8 + 7]] << 8);
                            dest += value2;
                        }

                        map2[0xC1] = a2[0x18 + 2]; // mov al, cl
                        map2[0xC3] = a2[0x18 + 0]; // mov al, bl
                        map2[0xC5] = a2[0x18 + 3]; // mov al, ch
                        map2[0xC7] = a2[0x18 + 1]; // mov al, bh
                        map2[0xE1] = a2[0x18 + 2]; // mov ah, cl
                        map2[0xE3] = a2[0x18 + 0]; // mov ah, bl
                        map2[0xE5] = a2[0x18 + 3]; // mov ah, ch
                        map2[0xE7] = a2[0x18 + 1]; // mov ah, bh

                        for (i = 0; i < 2; i++) {
                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[48 + i * 8 + 0]] << 16) | (map2[map1[48 + i * 8 + 1]] << 24) | (map2[map1[48 + i * 8 + 2]]) | (map2[map1[48 + i * 8 + 3]] << 8);
                            dest += value2;

                            dest_ptr = (unsigned int*)dest;
                            dest_ptr[0] = (map2[map1[48 + i * 8 + 4]] << 16) | (map2[map1[48 + i * 8 + 5]] << 24) | (map2[map1[48 + i * 8 + 6]]) | (map2[map1[48 + i * 8 + 7]] << 8);
                            dest += value2;
                        }

                        dest -= value2;

                        a2 += 32;
                        dest -= 4;
                        dest -= var_10;
                    }
                    break;
                case 11:
                    value2 = _mveBW;

                    for (i = 0; i < 32; i += 4) {
                        memcpy(dest, &a2[i * 2], 8);
                        dest += value2;
                    }

                    dest -= value2;

                    a2 += 64;
                    dest -= var_10;
                    break;
                case 12:
                    value2 = _mveBW;

                    for (i = 0; i < 4; i++) {
                        byte = a2[i * 4 + 0];
                        value1 = byte | (byte << 8);

                        byte = a2[i * 4 + 1];
                        value1 |= (byte << 16) | (byte << 24);

                        byte = a2[i * 4 + 2];
                        value2 = byte | (byte << 8);

                        byte = a2[i * 4 + 3];
                        value2 |= (byte << 16) | (byte << 24);

                        dest_ptr = (unsigned int*)dest;
                        dest_ptr[0] = value1;
                        dest_ptr[1] = value2;

                        dest_ptr = (unsigned int*)(dest + _mveBW);
                        dest_ptr[0] = value1;
                        dest_ptr[1] = value2;

                        dest += _mveBW * 2;
                    }

                    dest -= _mveBW;

                    a2 += 16;
                    dest -= var_10;
                    break;
                case 13:
                    byte = a2[0];
                    value1 = byte | (byte << 8) | (byte << 16) | (byte << 24);

                    byte = a2[1];
                    value2 = byte | (byte << 8) | (byte << 16) | (byte << 24);

                    for (i = 0; i < 2; i++) {
                        dest_ptr = (unsigned int*)dest;
                        dest_ptr[0] = value1;
                        dest_ptr[1] = value2;

                        dest_ptr = (unsigned int*)(dest + _mveBW);
                        dest_ptr[0] = value1;
                        dest_ptr[1] = value2;

                        dest += _mveBW * 2;
                    }

                    byte = a2[2];
                    value1 = byte | (byte << 8) | (byte << 16) | (byte << 24);

                    byte = a2[3];
                    value2 = byte | (byte << 8) | (byte << 16) | (byte << 24);

                    for (i = 0; i < 2; i++) {
                        dest_ptr = (unsigned int*)dest;
                        dest_ptr[0] = value1;
                        dest_ptr[1] = value2;

                        dest_ptr = (unsigned int*)(dest + _mveBW);
                        dest_ptr[0] = value1;
                        dest_ptr[1] = value2;

                        dest += _mveBW * 2;
                    }

                    dest -= _mveBW;

                    a2 += 4;
                    dest -= var_10;
                    break;
                case 14:
                case 15:
                    if (v7 == 14) {
                        byte = *a2++;
                        value1 = byte | (byte << 8) | (byte << 16) | (byte << 24);
                        value2 = value1;
                    } else {
                        byte = loadUInt16LE(a2);
                        a2 += 2;
                        value1 = byte | (byte << 16);
                        value2 = value1;
                        value2 = (value2 << 8) | (value2 >> (32 - 8));
                    }

                    for (i = 0; i < 4; i++) {
                        dest_ptr = (unsigned int*)dest;
                        dest_ptr[0] = value1;
                        dest_ptr[1] = value1;
                        dest += _mveBW;

                        dest_ptr = (unsigned int*)dest;
                        dest_ptr[0] = value2;
                        dest_ptr[1] = value2;
                        dest += _mveBW;
                    }

                    dest -= _mveBW;

                    dest -= var_10;
                    break;
                }
            }
        }

        dest += var_8;
    }
    return true;
}

constexpr uint16_t loadUInt16LE(const uint8_t* b)
{
    return (b[1] << 8) | b[0];
}

constexpr uint32_t loadUInt32LE(const uint8_t* b)
{
    return (b[3] << 24) | (b[2] << 16) | (b[1] << 8) | b[0];
}

int getOffset(uint16_t v)
{
    return static_cast<int8_t>(v & 0xFF) + dword_51F018[v >> 8];
}

} // namespace fallout

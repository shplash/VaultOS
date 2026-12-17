// Implementation of the minimal SDL stub (tests/stubs/SDL.h). Audio streams
// are identity byte queues (no format conversion); surfaces wrap caller
// pixels. Enough to exercise the platform/movie/audio logic on the host.
#include <SDL.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <deque>
#include <thread>

struct SDL_AudioStream {
    std::deque<unsigned char> bytes;
};

extern "C" {

SDL_Surface* SDL_CreateRGBSurfaceFrom(void* pixels, int width, int height, int depth,
    int pitch, Uint32, Uint32, Uint32, Uint32)
{
    if (pixels == nullptr || width <= 0 || height <= 0) {
        return nullptr;
    }
    SDL_Surface* surface = static_cast<SDL_Surface*>(calloc(1, sizeof(SDL_Surface)));
    if (surface == nullptr) {
        return nullptr;
    }
    surface->format = static_cast<SDL_PixelFormat*>(calloc(1, sizeof(SDL_PixelFormat)));
    surface->format->BytesPerPixel = static_cast<Uint8>(depth / 8);
    surface->w = width;
    surface->h = height;
    surface->pitch = pitch;
    surface->pixels = pixels;
    return surface;
}

void SDL_FreeSurface(SDL_Surface* surface)
{
    if (surface != nullptr) {
        free(surface->format);
        free(surface);
    }
}

int SDL_LockSurface(SDL_Surface* surface)
{
    if (surface == nullptr) {
        return -1;
    }
    surface->locked++;
    return 0;
}

void SDL_UnlockSurface(SDL_Surface* surface)
{
    if (surface != nullptr && surface->locked > 0) {
        surface->locked--;
    }
}

static Uint32 g_wasInit = 0;

int SDL_InitSubSystem(Uint32 flags)
{
    g_wasInit |= flags;
    return 0;
}

void SDL_QuitSubSystem(Uint32 flags)
{
    g_wasInit &= ~flags;
}

Uint32 SDL_WasInit(Uint32 flags)
{
    return g_wasInit & flags;
}

SDL_AudioDeviceID SDL_OpenAudioDevice(const char*, int,
    const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int)
{
    if (desired == nullptr || desired->freq <= 0) {
        return 0;
    }
    if (obtained != nullptr) {
        *obtained = *desired;
    }
    return 1;
}

void SDL_CloseAudioDevice(SDL_AudioDeviceID) {}
void SDL_PauseAudioDevice(SDL_AudioDeviceID, int) {}

SDL_AudioStream* SDL_NewAudioStream(Uint16, Uint8 srcChannels, int srcRate,
    Uint16, Uint8 dstChannels, int dstRate)
{
    if (srcChannels == 0 || dstChannels == 0 || srcRate <= 0 || dstRate <= 0) {
        return nullptr;
    }
    return new SDL_AudioStream();
}

void SDL_FreeAudioStream(SDL_AudioStream* stream)
{
    delete stream;
}

int SDL_AudioStreamPut(SDL_AudioStream* stream, const void* buf, int len)
{
    if (stream == nullptr || buf == nullptr || len < 0) {
        return -1;
    }
    const unsigned char* bytes = static_cast<const unsigned char*>(buf);
    stream->bytes.insert(stream->bytes.end(), bytes, bytes + len);
    return 0;
}

int SDL_AudioStreamGet(SDL_AudioStream* stream, void* buf, int len)
{
    if (stream == nullptr || buf == nullptr || len < 0) {
        return -1;
    }
    const int count = len < static_cast<int>(stream->bytes.size())
        ? len : static_cast<int>(stream->bytes.size());
    unsigned char* out = static_cast<unsigned char*>(buf);
    for (int i = 0; i < count; i++) {
        out[i] = stream->bytes.front();
        stream->bytes.pop_front();
    }
    return count;
}

int SDL_AudioStreamAvailable(SDL_AudioStream* stream)
{
    return stream == nullptr ? -1 : static_cast<int>(stream->bytes.size());
}

int SDL_AudioStreamFlush(SDL_AudioStream* stream)
{
    return stream == nullptr ? -1 : 0;
}

void SDL_AudioStreamClear(SDL_AudioStream* stream)
{
    if (stream != nullptr) {
        stream->bytes.clear();
    }
}

void SDL_MixAudioFormat(Uint8* dst, const Uint8* src, Uint16, Uint32 len, int)
{
    if (dst != nullptr && src != nullptr) {
        memcpy(dst, src, len);
    }
}

Uint32 SDL_GetTicks(void)
{
    return static_cast<Uint32>(SDL_GetTicks64());
}

Uint64 SDL_GetTicks64(void)
{
    using namespace std::chrono;
    static const steady_clock::time_point start = steady_clock::now();
    return static_cast<Uint64>(duration_cast<milliseconds>(steady_clock::now() - start).count());
}

void SDL_Delay(Uint32 ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

int SDL_strcasecmp(const char* s1, const char* s2)
{
    return strcasecmp(s1, s2);
}

int SDL_strncasecmp(const char* s1, const char* s2, size_t maxlen)
{
    return strncasecmp(s1, s2, maxlen);
}

char* SDL_strupr(char* string)
{
    for (char* p = string; *p != '\0'; p++) {
        if (*p >= 'a' && *p <= 'z') *p = static_cast<char>(*p - 'a' + 'A');
    }
    return string;
}

char* SDL_strlwr(char* string)
{
    for (char* p = string; *p != '\0'; p++) {
        if (*p >= 'A' && *p <= 'Z') *p = static_cast<char>(*p - 'A' + 'a');
    }
    return string;
}

char* SDL_itoa(int value, char* string, int radix)
{
    // Only radix 10 is used by the code under test.
    (void)radix;
    sprintf(string, "%d", value);
    return string;
}

char* SDL_strdup(const char* s)
{
    return s == nullptr ? nullptr : strdup(s);
}

} // extern "C"

// audio_engine references this host flag (defined by the GNW layer in the
// real build); provide it for the host tests.
namespace fallout {
bool GNW95_isActive = true;
} // namespace fallout

// Minimal SDL stub for host tests: just enough surface/audio/timer API for
// movie_lib, audio_engine, platform_compat and fps_limiter to compile and run
// without the real SDL. Implemented in tests/sdl_stub.cc. Test-only; never
// shipped.
#ifndef VAULTOS_TEST_SDL_STUB_H
#define VAULTOS_TEST_SDL_STUB_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t Uint8;
typedef uint16_t Uint16;
typedef uint32_t Uint32;
typedef int16_t Sint16;
typedef int32_t Sint32;
typedef uint64_t Uint64;
typedef int SDL_bool;

#define SDL_INIT_AUDIO 0x00000010u
#define SDL_AUDIO_ALLOW_ANY_CHANGE 0x0000000f
#define AUDIO_S8 0x8008
#define AUDIO_S16 0x8010
#define AUDIO_S16LSB 0x8010
#define SDL_MIX_MAXVOLUME 128

typedef struct SDL_PixelFormat {
    Uint32 format;
    Uint8 BytesPerPixel;
} SDL_PixelFormat;

typedef struct SDL_Surface {
    Uint32 flags;
    SDL_PixelFormat* format;
    int w, h;
    int pitch;
    void* pixels;
    int locked;
} SDL_Surface;

SDL_Surface* SDL_CreateRGBSurfaceFrom(void* pixels, int width, int height, int depth,
    int pitch, Uint32 Rmask, Uint32 Gmask, Uint32 Bmask, Uint32 Amask);
void SDL_FreeSurface(SDL_Surface* surface);
int SDL_LockSurface(SDL_Surface* surface);
void SDL_UnlockSurface(SDL_Surface* surface);

typedef Uint32 SDL_AudioDeviceID;
typedef struct SDL_AudioSpec {
    int freq;
    Uint16 format;
    Uint8 channels;
    Uint8 silence;
    Uint16 samples;
    Uint16 padding;
    Uint32 size;
    void (*callback)(void* userdata, Uint8* stream, int len);
    void* userdata;
} SDL_AudioSpec;

typedef struct SDL_AudioStream SDL_AudioStream;

int SDL_InitSubSystem(Uint32 flags);
void SDL_QuitSubSystem(Uint32 flags);
Uint32 SDL_WasInit(Uint32 flags);
SDL_AudioDeviceID SDL_OpenAudioDevice(const char* device, int iscapture,
    const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int allowed_changes);
void SDL_CloseAudioDevice(SDL_AudioDeviceID dev);
void SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int pause_on);
SDL_AudioStream* SDL_NewAudioStream(Uint16 src_format, Uint8 src_channels, int src_rate,
    Uint16 dst_format, Uint8 dst_channels, int dst_rate);
void SDL_FreeAudioStream(SDL_AudioStream* stream);
int SDL_AudioStreamPut(SDL_AudioStream* stream, const void* buf, int len);
int SDL_AudioStreamGet(SDL_AudioStream* stream, void* buf, int len);
int SDL_AudioStreamAvailable(SDL_AudioStream* stream);
int SDL_AudioStreamFlush(SDL_AudioStream* stream);
void SDL_AudioStreamClear(SDL_AudioStream* stream);
void SDL_MixAudioFormat(Uint8* dst, const Uint8* src, Uint16 format, Uint32 len, int volume);

Uint32 SDL_GetTicks(void);
Uint64 SDL_GetTicks64(void);
void SDL_Delay(Uint32 ms);

int SDL_strcasecmp(const char* s1, const char* s2);
int SDL_strncasecmp(const char* s1, const char* s2, size_t maxlen);
char* SDL_strupr(char* string);
char* SDL_strlwr(char* string);
char* SDL_itoa(int value, char* string, int radix);
char* SDL_strdup(const char* s);

#ifdef __cplusplus
}
#endif

#endif

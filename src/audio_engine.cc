#include "audio_engine.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include <SDL.h>

namespace fallout {

#define AUDIO_ENGINE_SOUND_BUFFERS 8

// Lock ownership state. The buffer mutex itself stays held by the locking
// thread between Lock and Unlock (so the mixer cannot read a range while the
// game writes it), which means this state cannot be guarded by that mutex:
// Release/Exit must be able to inspect it without acquiring a mutex another
// thread holds. It is therefore guarded by its own small mutex, always taken
// either alone or after the buffer mutex, never the other way round while
// both are held.
enum class AudioEngineLockState {
    Unlocked,
    // A Lock call has claimed the buffer but not yet returned pointers.
    Locking,
    Locked,
};

struct AudioEngineSoundBuffer {
    bool active = false;
    unsigned int size = 0;
    int bitsPerSample = 0;
    int channels = 0;
    int rate = 0;
    void* data = nullptr;
    int volume = SDL_MIX_MAXVOLUME;
    int pan = 0;
    bool playing = false;
    bool looping = false;
    // Non-looping playback has reached the end and the SDL stream has been
    // flushed; converted tail audio is still being drained to the device.
    bool draining = false;
    unsigned int pos = 0;
    SDL_AudioStream* stream = nullptr;
    std::recursive_mutex mutex;

    std::mutex lockMutex;
    AudioEngineLockState lockState = AudioEngineLockState::Unlocked;
    std::thread::id lockOwner;
    void* lockedPtr1 = nullptr;
    unsigned int lockedBytes1 = 0;
    void* lockedPtr2 = nullptr;
    unsigned int lockedBytes2 = 0;
    // Release/Exit was requested while the buffer was locked. The buffer is
    // freed by Unlock instead of being force-unlocked or freed under the
    // writer. The slot is not reusable until then.
    bool pendingRelease = false;
};

extern bool GNW95_isActive;

static bool soundBufferIsValid(int soundBufferIndex);
static void audioEngineMixin(void* userData, Uint8* stream, int length);

static SDL_AudioSpec gAudioEngineSpec;
// SDL names no device with 0, not with -1: a failed opening has to be told
// apart from a device with a low number.
static SDL_AudioDeviceID gAudioEngineDeviceId = 0;
static AudioEngineSoundBuffer gAudioEngineSoundBuffers[AUDIO_ENGINE_SOUND_BUFFERS];

// Guards device id, spec, subsystem and exit state. Lock order is
// engine -> buffer -> lock-state; no path takes the engine mutex while
// holding a buffer mutex.
static std::mutex gAudioEngineMutex;
static bool gAudioEngineSubsystemInitialized = false;
static bool gAudioEngineExitPending = false;
// Mirrors "device open and not exiting" for callers that must not take the
// engine mutex (notably Lock, which may run while Exit is in progress).
static std::atomic<bool> gAudioEngineInitialized { false };

static bool audioEngineIsInitialized()
{
    return gAudioEngineInitialized.load();
}

static bool soundBufferIsValid(int soundBufferIndex)
{
    return soundBufferIndex >= 0 && soundBufferIndex < AUDIO_ENGINE_SOUND_BUFFERS;
}

static int soundBufferFrameSize(const AudioEngineSoundBuffer* soundBuffer)
{
    return soundBuffer->bitsPerSample / 8 * soundBuffer->channels;
}

static bool soundBufferIsPendingRelease(AudioEngineSoundBuffer* soundBuffer)
{
    std::lock_guard<std::mutex> lock(soundBuffer->lockMutex);
    return soundBuffer->pendingRelease;
}

// Caller must hold the buffer mutex.
static bool soundBufferIsUsableLocked(AudioEngineSoundBuffer* soundBuffer)
{
    return soundBuffer->active && soundBuffer->data != nullptr && soundBuffer->stream != nullptr
        && !soundBufferIsPendingRelease(soundBuffer);
}

// Caller must hold the buffer mutex and the buffer must not be locked.
static void soundBufferFreeLocked(AudioEngineSoundBuffer* soundBuffer)
{
    soundBuffer->active = false;
    soundBuffer->playing = false;
    soundBuffer->looping = false;
    soundBuffer->draining = false;
    soundBuffer->pos = 0;
    soundBuffer->size = 0;
    soundBuffer->bitsPerSample = 0;
    soundBuffer->channels = 0;
    soundBuffer->rate = 0;
    soundBuffer->volume = SDL_MIX_MAXVOLUME;
    soundBuffer->pan = 0;

    std::free(soundBuffer->data);
    soundBuffer->data = nullptr;

    if (soundBuffer->stream != nullptr) {
        SDL_FreeAudioStream(soundBuffer->stream);
        soundBuffer->stream = nullptr;
    }

    std::lock_guard<std::mutex> lock(soundBuffer->lockMutex);
    soundBuffer->lockState = AudioEngineLockState::Unlocked;
    soundBuffer->lockOwner = std::thread::id();
    soundBuffer->lockedPtr1 = nullptr;
    soundBuffer->lockedBytes1 = 0;
    soundBuffer->lockedPtr2 = nullptr;
    soundBuffer->lockedBytes2 = 0;
    soundBuffer->pendingRelease = false;
}

enum class AudioEngineReleaseResult {
    Inactive,
    Freed,
    // Locked by a writer; freeing is deferred to Unlock.
    Deferred,
};

// Frees the buffer now if it is not locked, otherwise marks it for freeing
// on Unlock. Never force-unlocks another thread's lock and never frees data
// a writer may still write through. Works whether or not the device is
// still initialized, so release after exit still frees.
static AudioEngineReleaseResult soundBufferRequestRelease(AudioEngineSoundBuffer* soundBuffer)
{
    {
        std::lock_guard<std::mutex> lock(soundBuffer->lockMutex);
        if (soundBuffer->lockState != AudioEngineLockState::Unlocked) {
            soundBuffer->pendingRelease = true;
            return AudioEngineReleaseResult::Deferred;
        }
    }

    std::unique_lock<std::recursive_mutex> lock(soundBuffer->mutex, std::defer_lock);
    if (!lock.try_lock()) {
        // Held by the mixer or a short API call, or a Lock claimed the
        // buffer after the check above. Only the latter can hold it for
        // long, and it is visible in the lock state.
        {
            std::lock_guard<std::mutex> lockState(soundBuffer->lockMutex);
            if (soundBuffer->lockState != AudioEngineLockState::Unlocked) {
                soundBuffer->pendingRelease = true;
                return AudioEngineReleaseResult::Deferred;
            }
        }
        // Short holder: wait for it. The lock-state mutex must not be
        // held here; the holder may need it (e.g. the mixer checking
        // pendingRelease) before it releases the buffer mutex.
        lock.lock();
    }

    {
        std::lock_guard<std::mutex> lockState(soundBuffer->lockMutex);
        if (soundBuffer->lockState != AudioEngineLockState::Unlocked) {
            // Locked by this thread (recursive mutex): defer to Unlock
            // rather than freeing under our own pointers.
            soundBuffer->pendingRelease = true;
            return AudioEngineReleaseResult::Deferred;
        }
    }

    if (!soundBuffer->active) {
        std::lock_guard<std::mutex> lockState(soundBuffer->lockMutex);
        soundBuffer->pendingRelease = false;
        return AudioEngineReleaseResult::Inactive;
    }

    soundBufferFreeLocked(soundBuffer);
    return AudioEngineReleaseResult::Freed;
}

// Caller must hold gAudioEngineMutex. Releases every buffer, then closes
// the device and quits the subsystem. If a buffer is still locked the
// device is left open (closing it could block on a mixer callback waiting
// for that lock, and freeing would race the writer) and exit completes in
// Unlock once the last lock is released.
static bool audioEngineCompleteExitLocked()
{
    gAudioEngineInitialized.store(false);

    bool deferred = false;
    for (int index = 0; index < AUDIO_ENGINE_SOUND_BUFFERS; index++) {
        if (soundBufferRequestRelease(&(gAudioEngineSoundBuffers[index])) == AudioEngineReleaseResult::Deferred) {
            deferred = true;
        }
    }

    if (deferred) {
        gAudioEngineExitPending = true;
        return false;
    }

    if (gAudioEngineDeviceId != 0) {
        SDL_CloseAudioDevice(gAudioEngineDeviceId);
        gAudioEngineDeviceId = 0;
    }

    std::memset(&gAudioEngineSpec, 0, sizeof(gAudioEngineSpec));

    if (gAudioEngineSubsystemInitialized) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        gAudioEngineSubsystemInitialized = false;
    }

    gAudioEngineExitPending = false;
    return true;
}

// After a deferred release has been freed by Unlock, finish a deferred exit
// if that was the last locked buffer.
static void audioEngineMaybeCompleteExit()
{
    std::lock_guard<std::mutex> lock(gAudioEngineMutex);
    if (gAudioEngineExitPending) {
        audioEngineCompleteExitLocked();
    }
}

static void audioEngineMixin(void* userData, Uint8* stream, int length)
{
    (void)userData;

    if (stream == nullptr || length <= 0) {
        return;
    }

    std::memset(stream, gAudioEngineSpec.silence, length);

    if (!GNW95_isActive) {
        return;
    }

    for (int index = 0; index < AUDIO_ENGINE_SOUND_BUFFERS; index++) {
        AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[index]);
        std::lock_guard<std::recursive_mutex> lock(soundBuffer->mutex);

        if (!soundBuffer->active || !soundBuffer->playing || soundBufferIsPendingRelease(soundBuffer)) {
            continue;
        }

        const int srcFrameSize = soundBufferFrameSize(soundBuffer);
        if (srcFrameSize <= 0 || soundBuffer->data == nullptr || soundBuffer->stream == nullptr
            || soundBuffer->size < (unsigned int)srcFrameSize) {
            soundBuffer->playing = false;
            soundBuffer->draining = false;
            continue;
        }

        alignas(4) unsigned char buffer[1024];
        int pos = 0;
        // Consecutive frames put into the stream that produced no output.
        // Legitimate rate conversion needs only a handful; a stream that
        // never produces output must not spin here holding the buffer mutex.
        int noProgressFrames = 0;
        const int maxNoProgressFrames = 16384;

        while (pos < length) {
            int remaining = length - pos;
            if (remaining > (int)sizeof(buffer)) {
                remaining = (int)sizeof(buffer);
            }

            if (!soundBuffer->draining) {
                // A frame that would run past the end starts over only when
                // the buffer loops; otherwise the stream is flushed and its
                // converted tail drained instead of being truncated.
                if (soundBuffer->pos + (unsigned int)srcFrameSize > soundBuffer->size) {
                    if (soundBuffer->looping) {
                        soundBuffer->pos = 0;
                    } else if (SDL_AudioStreamFlush(soundBuffer->stream) == -1) {
                        soundBuffer->playing = false;
                        SDL_AudioStreamClear(soundBuffer->stream);
                        break;
                    } else {
                        soundBuffer->draining = true;
                    }
                }

                if (!soundBuffer->draining) {
                    const unsigned char* src = (unsigned char*)soundBuffer->data + soundBuffer->pos;
                    if (SDL_AudioStreamPut(soundBuffer->stream, src, srcFrameSize) == -1) {
                        soundBuffer->playing = false;
                        SDL_AudioStreamClear(soundBuffer->stream);
                        break;
                    }
                    soundBuffer->pos += (unsigned int)srcFrameSize;

                    if (soundBuffer->pos >= soundBuffer->size) {
                        if (soundBuffer->looping) {
                            soundBuffer->pos %= soundBuffer->size;
                        } else if (SDL_AudioStreamFlush(soundBuffer->stream) == -1) {
                            soundBuffer->playing = false;
                            SDL_AudioStreamClear(soundBuffer->stream);
                            break;
                        } else {
                            soundBuffer->draining = true;
                        }
                    }
                }
            }

            const int bytesRead = SDL_AudioStreamGet(soundBuffer->stream, buffer, remaining);
            if (bytesRead < 0 || bytesRead > remaining) {
                soundBuffer->playing = false;
                soundBuffer->draining = false;
                SDL_AudioStreamClear(soundBuffer->stream);
                break;
            }

            if (bytesRead == 0) {
                if (soundBuffer->draining) {
                    // Flushed stream is empty: playback really is over.
                    soundBuffer->playing = false;
                    soundBuffer->draining = false;
                    SDL_AudioStreamClear(soundBuffer->stream);
                    break;
                }
                if (++noProgressFrames > maxNoProgressFrames) {
                    break;
                }
                continue;
            }
            noProgressFrames = 0;

            // Pan is applied to the converted samples; SetPan only accepts
            // a non-centre value when the device is stereo S16, which is
            // the format handled here.
            if (soundBuffer->pan != 0 && gAudioEngineSpec.format == AUDIO_S16 && gAudioEngineSpec.channels == 2) {
                const int pan = std::clamp(soundBuffer->pan, -10000, 10000);
                const int leftGain = pan > 0 ? 10000 - pan : 10000;
                const int rightGain = pan < 0 ? 10000 + pan : 10000;
                std::int16_t* samples = reinterpret_cast<std::int16_t*>(buffer);
                const int frames = bytesRead / (int)(sizeof(std::int16_t) * 2);
                for (int frame = 0; frame < frames; frame++) {
                    samples[frame * 2] = (std::int16_t)((int)samples[frame * 2] * leftGain / 10000);
                    samples[frame * 2 + 1] = (std::int16_t)((int)samples[frame * 2 + 1] * rightGain / 10000);
                }
            }

            SDL_MixAudioFormat(stream + pos, buffer, gAudioEngineSpec.format, bytesRead, soundBuffer->volume);
            pos += bytesRead;
        }
    }
}

bool audioEngineInit()
{
    std::lock_guard<std::mutex> lock(gAudioEngineMutex);

    if (audioEngineIsInitialized()) {
        return true;
    }

    // A previous exit deferred on a locked buffer, or stray buffers from a
    // failed teardown: finish cleaning up before opening a new device, and
    // refuse to re-init while a writer still holds a buffer.
    if (gAudioEngineExitPending || gAudioEngineDeviceId != 0) {
        if (!audioEngineCompleteExitLocked()) {
            return false;
        }
    }

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) == -1) {
        return false;
    }
    gAudioEngineSubsystemInitialized = true;

    SDL_AudioSpec desiredSpec;
    std::memset(&desiredSpec, 0, sizeof(desiredSpec));
    desiredSpec.freq = 22050;
    desiredSpec.format = AUDIO_S16;
    desiredSpec.channels = 2;
    desiredSpec.samples = 1024;
    desiredSpec.callback = audioEngineMixin;
    desiredSpec.userdata = nullptr;

    std::memset(&gAudioEngineSpec, 0, sizeof(gAudioEngineSpec));
    gAudioEngineDeviceId = SDL_OpenAudioDevice(nullptr, 0, &desiredSpec, &gAudioEngineSpec, SDL_AUDIO_ALLOW_ANY_CHANGE);
    if (gAudioEngineDeviceId == 0 || gAudioEngineSpec.freq <= 0 || gAudioEngineSpec.channels < 1
        || gAudioEngineSpec.format == 0) {
        if (gAudioEngineDeviceId != 0) {
            SDL_CloseAudioDevice(gAudioEngineDeviceId);
            gAudioEngineDeviceId = 0;
        }
        std::memset(&gAudioEngineSpec, 0, sizeof(gAudioEngineSpec));
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        gAudioEngineSubsystemInitialized = false;
        return false;
    }

    gAudioEngineInitialized.store(true);
    SDL_PauseAudioDevice(gAudioEngineDeviceId, 0);

    return true;
}

void audioEngineExit()
{
    std::lock_guard<std::mutex> lock(gAudioEngineMutex);
    // Idempotent. If a buffer is locked this defers freeing it (and closing
    // the device) to Unlock rather than force-unlocking the writer.
    audioEngineCompleteExitLocked();
}

void audioEnginePause()
{
    std::lock_guard<std::mutex> lock(gAudioEngineMutex);
    if (audioEngineIsInitialized() && gAudioEngineDeviceId != 0) {
        SDL_PauseAudioDevice(gAudioEngineDeviceId, 1);
    }
}

void audioEngineResume()
{
    std::lock_guard<std::mutex> lock(gAudioEngineMutex);
    if (audioEngineIsInitialized() && gAudioEngineDeviceId != 0) {
        SDL_PauseAudioDevice(gAudioEngineDeviceId, 0);
    }
}

int audioEngineCreateSoundBuffer(unsigned int size, int bitsPerSample, int channels, int rate)
{
    // Whitelist the formats the mixer and stream conversion actually
    // support. Anything else can make the source frame size zero or
    // negative, or disagree with the SDL stream format.
    if (size == 0 || (bitsPerSample != 8 && bitsPerSample != 16)
        || (channels != 1 && channels != 2) || rate <= 0 || rate > 384000) {
        return -1;
    }

    const int frameSize = bitsPerSample / 8 * channels;
    if (frameSize <= 0 || size % (unsigned int)frameSize != 0) {
        return -1;
    }

    // Holding the engine mutex while claiming a slot keeps Exit from
    // closing the device (and invalidating the spec) mid-creation.
    std::lock_guard<std::mutex> engineLock(gAudioEngineMutex);
    if (!audioEngineIsInitialized()) {
        return -1;
    }

    for (int index = 0; index < AUDIO_ENGINE_SOUND_BUFFERS; index++) {
        AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[index]);
        std::lock_guard<std::recursive_mutex> lock(soundBuffer->mutex);

        if (soundBuffer->active || soundBufferIsPendingRelease(soundBuffer)) {
            continue;
        }
        {
            std::lock_guard<std::mutex> lockState(soundBuffer->lockMutex);
            if (soundBuffer->lockState != AudioEngineLockState::Unlocked) {
                continue;
            }
        }

        soundBuffer->size = size;
        soundBuffer->bitsPerSample = bitsPerSample;
        soundBuffer->channels = channels;
        soundBuffer->rate = rate;
        soundBuffer->volume = SDL_MIX_MAXVOLUME;
        soundBuffer->pan = 0;
        soundBuffer->playing = false;
        soundBuffer->looping = false;
        soundBuffer->draining = false;
        soundBuffer->pos = 0;
        // Zero-initialized so playing before filling emits silence (the
        // 8-bit format used here is signed), not heap contents.
        soundBuffer->data = std::calloc(1, size);
        soundBuffer->stream = SDL_NewAudioStream(bitsPerSample == 16 ? AUDIO_S16 : AUDIO_S8, channels, rate,
            gAudioEngineSpec.format, gAudioEngineSpec.channels, gAudioEngineSpec.freq);

        // A buffer with no memory or no stream is not a buffer the mixer
        // can read: it is handed back as a failure rather than returned
        // active and read through a null pointer.
        if (soundBuffer->data == nullptr || soundBuffer->stream == nullptr) {
            soundBufferFreeLocked(soundBuffer);
            return -1;
        }

        soundBuffer->active = true;
        return index;
    }

    return -1;
}

bool audioEngineSoundBufferRelease(int soundBufferIndex)
{
    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    // Deliberately no initialized check: release after exit must still
    // free. If the buffer is locked, freeing is deferred to Unlock and
    // this still reports success; the slot stays occupied until then.
    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    return soundBufferRequestRelease(soundBuffer) != AudioEngineReleaseResult::Inactive;
}

bool audioEngineSoundBufferSetVolume(int soundBufferIndex, int volume)
{
    if (!audioEngineIsInitialized() || !soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::recursive_mutex> lock(soundBuffer->mutex);

    if (!soundBufferIsUsableLocked(soundBuffer)) {
        return false;
    }

    soundBuffer->volume = std::clamp(volume, 0, SDL_MIX_MAXVOLUME);

    return true;
}

bool audioEngineSoundBufferGetVolume(int soundBufferIndex, int* volumePtr)
{
    if (volumePtr == nullptr || !audioEngineIsInitialized() || !soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::recursive_mutex> lock(soundBuffer->mutex);

    if (!soundBufferIsUsableLocked(soundBuffer)) {
        return false;
    }

    *volumePtr = soundBuffer->volume;

    return true;
}

bool audioEngineSoundBufferSetPan(int soundBufferIndex, int pan)
{
    if (!audioEngineIsInitialized() || !soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::recursive_mutex> lock(soundBuffer->mutex);

    if (!soundBufferIsUsableLocked(soundBuffer)) {
        return false;
    }

    pan = std::clamp(pan, -10000, 10000);

    // Pan is applied to converted stereo S16 samples in the mixer. On any
    // other device format it is reported unsupported instead of being
    // silently ignored while returning success.
    if (pan != 0 && (gAudioEngineSpec.format != AUDIO_S16 || gAudioEngineSpec.channels != 2)) {
        return false;
    }

    soundBuffer->pan = pan;

    return true;
}

bool audioEngineSoundBufferPlay(int soundBufferIndex, unsigned int flags)
{
    if (!audioEngineIsInitialized() || !soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::recursive_mutex> lock(soundBuffer->mutex);

    if (!soundBufferIsUsableLocked(soundBuffer)) {
        return false;
    }

    soundBuffer->playing = true;

    // Every Play says whether it loops, rather than only ever setting the flag:
    // a buffer played again without it must stop at the end this time.
    soundBuffer->looping = (flags & AUDIO_ENGINE_SOUND_BUFFER_PLAY_LOOPING) != 0;
    if (soundBuffer->looping) {
        soundBuffer->draining = false;
    }

    return true;
}

bool audioEngineSoundBufferStop(int soundBufferIndex)
{
    if (!audioEngineIsInitialized() || !soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::recursive_mutex> lock(soundBuffer->mutex);

    if (!soundBufferIsUsableLocked(soundBuffer)) {
        return false;
    }

    soundBuffer->playing = false;
    soundBuffer->draining = false;
    // Drop converted-but-unplayed audio so a later Play does not emit
    // stale samples from before the stop.
    SDL_AudioStreamClear(soundBuffer->stream);

    return true;
}

// Caller must hold the buffer mutex and the buffer must be usable.
static void soundBufferCurrentPositionsLocked(AudioEngineSoundBuffer* soundBuffer,
    unsigned int* readPosPtr, unsigned int* writePosPtr)
{
    const int frameSize = soundBufferFrameSize(soundBuffer);
    // pos can sit at size once the end is reached; report the last frame
    // rather than a position outside the buffer (or wrapping to 0, which
    // streaming callers would read as a whole extra loop).
    unsigned int readPos = soundBuffer->pos;
    if (readPos >= soundBuffer->size) {
        readPos = frameSize > 0 && soundBuffer->size >= (unsigned int)frameSize
            ? soundBuffer->size - (unsigned int)frameSize
            : 0;
    }

    if (readPosPtr != nullptr) {
        *readPosPtr = readPos;
    }

    if (writePosPtr != nullptr) {
        *writePosPtr = readPos;

        if (soundBuffer->playing && frameSize > 0 && soundBuffer->rate > 0) {
            // 15 ms lead, converted to the bytes the position is counted in
            // rather than added as frames: the game writes whole frames.
            // See: https://docs.microsoft.com/en-us/previous-versions/windows/desktop/mt708925(v=vs.85)#remarks
            const std::uint64_t leadFrames = (std::uint64_t)(unsigned int)soundBuffer->rate * 15 / 1000;
            const std::uint64_t leadBytes = leadFrames * (std::uint64_t)(unsigned int)frameSize;
            *writePosPtr = (unsigned int)(((std::uint64_t)readPos + leadBytes) % soundBuffer->size);
        }
    }
}

bool audioEngineSoundBufferGetCurrentPosition(int soundBufferIndex, unsigned int* readPosPtr, unsigned int* writePosPtr)
{
    if (!audioEngineIsInitialized() || !soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::recursive_mutex> lock(soundBuffer->mutex);

    if (!soundBufferIsUsableLocked(soundBuffer)) {
        return false;
    }

    soundBufferCurrentPositionsLocked(soundBuffer, readPosPtr, writePosPtr);

    return true;
}

bool audioEngineSoundBufferSetCurrentPosition(int soundBufferIndex, unsigned int pos)
{
    if (!audioEngineIsInitialized() || !soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::recursive_mutex> lock(soundBuffer->mutex);

    if (!soundBufferIsUsableLocked(soundBuffer)) {
        return false;
    }

    const int frameSize = soundBufferFrameSize(soundBuffer);
    unsigned int newPos = pos % soundBuffer->size;
    if (frameSize > 0) {
        newPos -= newPos % (unsigned int)frameSize;
    }
    soundBuffer->pos = newPos;
    soundBuffer->draining = false;
    // Seek: converted audio from the old position must not be emitted at
    // the new one.
    SDL_AudioStreamClear(soundBuffer->stream);

    return true;
}

bool audioEngineSoundBufferLock(int soundBufferIndex, unsigned int writePos, unsigned int writeBytes, void** audioPtr1, unsigned int* audioBytes1, void** audioPtr2, unsigned int* audioBytes2, unsigned int flags)
{
    // Out-parameters are validated as a set: the first pair is required,
    // the second pair must be both present or both absent. Present outputs
    // are cleared up front so a failed lock never leaves stale pointers.
    if (audioPtr1 != nullptr) {
        *audioPtr1 = nullptr;
    }
    if (audioBytes1 != nullptr) {
        *audioBytes1 = 0;
    }
    if (audioPtr2 != nullptr) {
        *audioPtr2 = nullptr;
    }
    if (audioBytes2 != nullptr) {
        *audioBytes2 = 0;
    }

    if (audioPtr1 == nullptr || audioBytes1 == nullptr
        || (audioPtr2 == nullptr) != (audioBytes2 == nullptr)) {
        return false;
    }

    if ((flags & ~(unsigned int)(AUDIO_ENGINE_SOUND_BUFFER_LOCK_FROM_WRITE_POS
            | AUDIO_ENGINE_SOUND_BUFFER_LOCK_ENTIRE_BUFFER)) != 0) {
        return false;
    }

    if (!audioEngineIsInitialized() || !soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);

    // Claim the lock before taking the buffer mutex so Release/Exit can
    // see (and defer to) this lock instead of blocking on the mutex or
    // freeing under the writer. A buffer already locked, or pending
    // release, cannot be locked again.
    {
        std::lock_guard<std::mutex> lock(soundBuffer->lockMutex);
        if (soundBuffer->pendingRelease
            || soundBuffer->lockState != AudioEngineLockState::Unlocked) {
            return false;
        }
        soundBuffer->lockState = AudioEngineLockState::Locking;
        soundBuffer->lockOwner = std::this_thread::get_id();
    }

    // The range stays locked until Unlock: the game writes through the
    // returned pointers, so releasing the mutex here would let the mixer
    // read the bytes while they are being written.
    soundBuffer->mutex.lock();

    bool pendingRelease = false;
    auto fail = [&]() {
        {
            std::lock_guard<std::mutex> lock(soundBuffer->lockMutex);
            soundBuffer->lockState = AudioEngineLockState::Unlocked;
            soundBuffer->lockOwner = std::thread::id();
            pendingRelease = soundBuffer->pendingRelease;
        }
        soundBuffer->mutex.unlock();
        if (pendingRelease) {
            soundBufferRequestRelease(soundBuffer);
            audioEngineMaybeCompleteExit();
        }
        return false;
    };

    if (!audioEngineIsInitialized() || !soundBuffer->active
        || soundBuffer->data == nullptr || soundBuffer->size == 0) {
        return fail();
    }

    if ((flags & AUDIO_ENGINE_SOUND_BUFFER_LOCK_FROM_WRITE_POS) != 0) {
        unsigned int currentWritePos = 0;
        soundBufferCurrentPositionsLocked(soundBuffer, nullptr, &currentWritePos);
        writePos = currentWritePos;
    }

    if ((flags & AUDIO_ENGINE_SOUND_BUFFER_LOCK_ENTIRE_BUFFER) != 0) {
        writeBytes = soundBuffer->size;
    }

    // A range outside the buffer would hand the game a pointer to memory
    // that is not the buffer's.
    if (writePos >= soundBuffer->size || writeBytes > soundBuffer->size) {
        return fail();
    }

    const std::uint64_t endPos = (std::uint64_t)writePos + writeBytes;
    void* ptr1 = (unsigned char*)soundBuffer->data + writePos;
    unsigned int bytes1 = writeBytes;
    void* ptr2 = nullptr;
    unsigned int bytes2 = 0;

    if (endPos > soundBuffer->size) {
        if (audioPtr2 == nullptr) {
            // Wrapping range with nowhere to report the second segment.
            return fail();
        }
        bytes1 = soundBuffer->size - writePos;
        ptr2 = soundBuffer->data;
        bytes2 = writeBytes - bytes1;
    }

    bool releaseRacedLock = false;
    {
        std::lock_guard<std::mutex> lock(soundBuffer->lockMutex);
        if (soundBuffer->pendingRelease) {
            // Release/Exit raced this lock; it deferred to us, so fail
            // and let the fail path free the buffer.
            releaseRacedLock = true;
        } else {
            soundBuffer->lockState = AudioEngineLockState::Locked;
            soundBuffer->lockedPtr1 = ptr1;
            soundBuffer->lockedBytes1 = bytes1;
            soundBuffer->lockedPtr2 = ptr2;
            soundBuffer->lockedBytes2 = bytes2;
        }
    }
    if (releaseRacedLock) {
        return fail();
    }

    *audioPtr1 = ptr1;
    *audioBytes1 = bytes1;
    if (audioPtr2 != nullptr) {
        *audioPtr2 = ptr2;
        *audioBytes2 = bytes2;
    }

    // The range stays locked until the caller says it is done with it.
    return true;
}

bool audioEngineSoundBufferUnlock(int soundBufferIndex, void* audioPtr1, unsigned int audioBytes1, void* audioPtr2, unsigned int audioBytes2)
{
    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    // Deliberately no initialized check: unlock after a deferred exit or
    // release is what frees the buffer and completes the exit.
    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);

    bool pendingRelease = false;
    {
        std::lock_guard<std::mutex> lock(soundBuffer->lockMutex);

        // Only the thread that locked the buffer may unlock it, and only
        // with the exact ranges Lock returned. Anything else leaves the
        // lock in place instead of unlocking a mutex we do not own.
        if (soundBuffer->lockState != AudioEngineLockState::Locked
            || soundBuffer->lockOwner != std::this_thread::get_id()
            || soundBuffer->lockedPtr1 != audioPtr1
            || soundBuffer->lockedBytes1 != audioBytes1
            || soundBuffer->lockedPtr2 != audioPtr2
            || soundBuffer->lockedBytes2 != audioBytes2) {
            return false;
        }

        pendingRelease = soundBuffer->pendingRelease;
        soundBuffer->lockState = AudioEngineLockState::Unlocked;
        soundBuffer->lockOwner = std::thread::id();
        soundBuffer->lockedPtr1 = nullptr;
        soundBuffer->lockedBytes1 = 0;
        soundBuffer->lockedPtr2 = nullptr;
        soundBuffer->lockedBytes2 = 0;
    }

    soundBuffer->mutex.unlock();

    if (pendingRelease) {
        soundBufferRequestRelease(soundBuffer);
        audioEngineMaybeCompleteExit();
    }

    return true;
}

bool audioEngineSoundBufferGetStatus(int soundBufferIndex, unsigned int* statusPtr)
{
    if (statusPtr == nullptr || !audioEngineIsInitialized() || !soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::recursive_mutex> lock(soundBuffer->mutex);

    if (!soundBufferIsUsableLocked(soundBuffer)) {
        return false;
    }

    *statusPtr = 0;

    if (soundBuffer->playing) {
        *statusPtr |= AUDIO_ENGINE_SOUND_BUFFER_STATUS_PLAYING;

        if (soundBuffer->looping) {
            *statusPtr |= AUDIO_ENGINE_SOUND_BUFFER_STATUS_LOOPING;
        }
    }

    return true;
}

} // namespace fallout

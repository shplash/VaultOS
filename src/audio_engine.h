#ifndef FALLOUT_AUDIO_ENGINE_H_
#define FALLOUT_AUDIO_ENGINE_H_

namespace fallout {

#define AUDIO_ENGINE_SOUND_BUFFER_LOCK_FROM_WRITE_POS 0x00000001
#define AUDIO_ENGINE_SOUND_BUFFER_LOCK_ENTIRE_BUFFER 0x00000002

#define AUDIO_ENGINE_SOUND_BUFFER_PLAY_LOOPING 0x00000001

#define AUDIO_ENGINE_SOUND_BUFFER_STATUS_PLAYING 0x00000001
#define AUDIO_ENGINE_SOUND_BUFFER_STATUS_LOOPING 0x00000004

// Init and exit are idempotent. Exit releases every sound buffer before
// closing the device; a buffer still locked at exit (or at Release) is not
// force-unlocked or freed under its writer -- freeing is deferred to the
// matching Unlock, and exit completes then. Re-init fails while such a
// deferred exit is outstanding.
bool audioEngineInit();
void audioEngineExit();
void audioEnginePause();
void audioEngineResume();
// Only 8/16 bits per sample, 1/2 channels, a positive sample rate and a
// size that is a whole number of frames are accepted; anything else
// returns -1. New buffers are zero-filled (silence).
int audioEngineCreateSoundBuffer(unsigned int size, int bitsPerSample, int channels, int rate);
// Works after exit as well as before it. Releasing a locked buffer defers
// the free to Unlock (see above) and still returns true.
bool audioEngineSoundBufferRelease(int soundBufferIndex);
// Volume is clamped to 0..SDL_MIX_MAXVOLUME.
bool audioEngineSoundBufferSetVolume(int soundBufferIndex, int volume);
bool audioEngineSoundBufferGetVolume(int soundBufferIndex, int* volumePtr);
// Pan is -10000 (full left) .. 10000 (full right), 0 is centre. A
// non-centre pan is only supported when the device format is stereo S16;
// otherwise this returns false rather than silently ignoring the value.
bool audioEngineSoundBufferSetPan(int soundBufferIndex, int pan);
bool audioEngineSoundBufferPlay(int soundBufferIndex, unsigned int flags);
bool audioEngineSoundBufferStop(int soundBufferIndex);
// Either out-parameter may be NULL. The write position leads the read
// position by 15 ms while playing.
bool audioEngineSoundBufferGetCurrentPosition(int soundBufferIndex, unsigned int* readPosPtr, unsigned int* writePosPtr);
bool audioEngineSoundBufferSetCurrentPosition(int soundBufferIndex, unsigned int pos);
// audioPtr1/audioBytes1 are required; audioPtr2/audioBytes2 must be both
// present or both NULL, and both are required if the range wraps. Present
// out-parameters are cleared on failure. A buffer can be locked only once
// at a time.
bool audioEngineSoundBufferLock(int soundBufferIndex, unsigned int writePos, unsigned int writeBytes, void** audioPtr1, unsigned int* audioBytes1, void** audioPtr2, unsigned int* audioBytes2, unsigned int flags);
// Only the thread that locked the buffer may unlock it, and only with the
// exact pointer/byte pairs Lock returned; anything else returns false and
// leaves the lock in place. Unlock also works after Release/Exit, where it
// performs the deferred free.
bool audioEngineSoundBufferUnlock(int soundBufferIndex, void* audioPtr1, unsigned int audioBytes1, void* audioPtr2, unsigned int audioBytes2);
bool audioEngineSoundBufferGetStatus(int soundBufferIndex, unsigned int* status);

} // namespace fallout

#endif /* FALLOUT_AUDIO_ENGINE_H_ */

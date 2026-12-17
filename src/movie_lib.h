#ifndef MOVIE_LIB_H
#define MOVIE_LIB_H

#include <SDL.h>

namespace fallout {

typedef void*(MveMallocFunc)(size_t size);
typedef void(MveFreeFunc)(void* ptr);
typedef bool MovieReadProc(void* handle, void* buffer, int count);
typedef void(MovieShowFrameProc)(SDL_Surface*, int, int, int, int, int, int, int, int);

void movieLibSetMemoryProcs(MveMallocFunc* mallocProc, MveFreeFunc* freeProc);
void movieLibSetReadProc(MovieReadProc* readProc);
void movieLibSetVolume(int volume);
void movieLibSetPan(int pan);
void _MVE_sfSVGA(int a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8, int a9);
void _MVE_sfCallbacks(MovieShowFrameProc* proc);
void movieLibSetPaletteEntriesProc(void (*fn)(unsigned char*, int, int));
// Control callback, polled while stepping and while waiting for frame/audio
// sync. Returning non-zero aborts the movie; returning 0 keeps playing.
// Passing NULL disables polling.
void _MVE_rmCallbacks(int (*fn)());
void _sub_4F4BB(int a1);
void _MVE_rmFrameCounts(int* a1, int* a2);
// Prepares a movie, ending any movie already active. a4 is the audio track
// index (0-15). Returns 0 on success, negative on failure.
int _MVE_rmPrepMovie(void* handle, int a2, int a3, char a4);
// Returns 0 when a frame was displayed, -1 at end-of-stream, on abort, or
// when no movie is active, and another negative code for a malformed or
// unsupported stream. Every terminal result ends the movie; subsequent
// calls return -1.
int _MVE_rmStepMovie();
void _MVE_rmEndMovie();
void _MVE_ReleaseMem();

} // namespace fallout

#endif /* MOVIE_LIB_H */

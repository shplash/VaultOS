#ifndef FALLOUT_IOS_ENGINE_PRESENT_H_
#define FALLOUT_IOS_ENGINE_PRESENT_H_

#ifdef __cplusplus
extern "C" {
#endif

// Presents one frame of 32-bit pixels. `pitch` is bytes per row and must be
// at least width * 4; anything else is rejected (returns 0) so the caller
// falls back to its own presentation instead of reading past the buffer.
int fallout_engine_present_frame(const void* pixels, int pitch, int width, int height);

void fallout_ios_present_shift(double points);

// Clears per-session presentation state (shift, pacing, cached texture and
// fit rect, resource-retry latch, per-game setting keys) and removes the
// present view, for the host's same-process relaunch/game-switch loop. The
// Metal device/pipeline are kept for reuse. Adapters call this on engine
// start and exit.
void fallout_engine_present_reset(void);

// The rectangle the last presented frame actually occupied, in window points
// (the aspect-fit/letterboxed area), so touch handling can map finger
// coordinates through the same fit instead of the whole window. Returns 1
// and fills any non-null outputs, or 0 when no frame has been presented
// since the last reset.
int fallout_engine_present_fit_rect(double* x, double* y, double* width, double* height);

#ifdef __cplusplus
}
#endif

#endif /* FALLOUT_IOS_ENGINE_PRESENT_H_ */

#ifndef FALLOUT_FPS_LIMITER_H_
#define FALLOUT_FPS_LIMITER_H_

namespace fallout {

// Not thread-safe: mark()/throttle() must be called from one thread (or
// externally synchronized), as with the shared limiter in the game loop.
class FpsLimiter {
public:
    // fps is clamped to 1..1000.
    FpsLimiter(unsigned int fps = 60);
    void mark();
    // Delays until one frame interval has passed since mark(). A no-op
    // before the first mark().
    void throttle() const;

private:
    const unsigned int _fps;
    unsigned int _ticks;
    bool _marked;
};

} // namespace fallout

#endif /* FALLOUT_FPS_LIMITER_H_ */

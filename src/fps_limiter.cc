#include "fps_limiter.h"

#include <algorithm>
#include <cstdint>

#include <SDL.h>

namespace fallout {

FpsLimiter::FpsLimiter(unsigned int fps)
    : _fps(std::clamp(fps, 1u, 1000u))
    , _ticks(0)
    , _marked(false)
{
}

void FpsLimiter::mark()
{
    _ticks = SDL_GetTicks();
    _marked = true;
}

void FpsLimiter::throttle() const
{
    if (!_marked) {
        return;
    }

    // Read the clock once and compute the delay in signed arithmetic: a
    // second read (or an unsigned subtraction) could underflow into an
    // enormous delay if the interval elapsed between reads. The unsigned
    // elapsed difference itself is wrap-safe for intervals under 2^32 ms.
    const std::uint32_t now = SDL_GetTicks();
    const std::int64_t elapsed = (std::int64_t)(std::uint32_t)(now - _ticks);
    const std::int64_t interval = 1000 / (std::int64_t)_fps;
    const std::int64_t delay = interval - elapsed;

    if (delay > 0) {
        SDL_Delay((Uint32)delay);
    }
}

} // namespace fallout

#include "pointer_registry.h"

#include <climits>
#include <mutex>

namespace fallout {

PointerRegistry* PointerRegistry::shared()
{
    // Intentionally leaked: handles may be fetched during teardown, after
    // a function-local static would have been destroyed. Initialization of
    // the static itself is thread-safe.
    static PointerRegistry* shared = new PointerRegistry();
    return shared;
}

PointerRegistry::PointerRegistry()
{
    // 0 is reserved for nullptr and -1 for caller error sentinels, so
    // start with 1 and only ever issue positive handles.
    _next = 1;
}

int PointerRegistry::store(void* ptr)
{
    if (ptr == nullptr) {
        return 0;
    }

    std::lock_guard<std::mutex> lock(_mutex);

    // No aliases: the same pointer always gets the same handle, so
    // removing it invalidates every copy.
    auto existing = _reverseMap.find(ptr);
    if (existing != _reverseMap.end()) {
        return existing->second;
    }

    // Find the next free positive handle, wrapping past INT_MAX back to 1
    // and skipping handles still in use. At most _map.size() + 1
    // candidates need checking before one must be free (unless every
    // positive handle is taken, which the bound also covers).
    std::uint32_t candidate = _next;
    const std::size_t maxAttempts = _map.size() + 1;
    for (std::size_t attempt = 0; attempt < maxAttempts; attempt++) {
        if (candidate == 0 || candidate > (std::uint32_t)INT_MAX) {
            candidate = 1;
        }
        if (_map.find((int)candidate) == _map.end()) {
            const int ref = (int)candidate;
            _next = candidate >= (std::uint32_t)INT_MAX ? 1 : candidate + 1;
            _map[ref] = ptr;
            _reverseMap[ptr] = ref;
            return ref;
        }
        candidate++;
    }

    return 0;
}

void* PointerRegistry::fetch(int ref, bool remove)
{
    if (ref <= 0) {
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(_mutex);

    // find(), not operator[]: fetching an unknown handle must not insert
    // an entry for it.
    auto it = _map.find(ref);
    if (it == _map.end()) {
        return nullptr;
    }

    void* ptr = it->second;
    if (remove) {
        _map.erase(it);
        auto reverse = _reverseMap.find(ptr);
        if (reverse != _reverseMap.end() && reverse->second == ref) {
            _reverseMap.erase(reverse);
        }
    }
    return ptr;
}

bool PointerRegistry::remove(int ref)
{
    if (ref <= 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(_mutex);

    auto it = _map.find(ref);
    if (it == _map.end()) {
        return false;
    }

    void* ptr = it->second;
    _map.erase(it);
    auto reverse = _reverseMap.find(ptr);
    if (reverse != _reverseMap.end() && reverse->second == ref) {
        _reverseMap.erase(reverse);
    }
    return true;
}

int ptrToInt(void* ptr)
{
    return PointerRegistry::shared()->store(ptr);
}

void* intToPtr(int ref, bool remove)
{
    return PointerRegistry::shared()->fetch(ref, remove);
}

} // namespace fallout

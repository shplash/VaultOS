#ifndef FALLOUT_POINTER_REGISTRY_H_
#define FALLOUT_POINTER_REGISTRY_H_

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace fallout {

// Maps pointers to small integer handles and back, for APIs that pass
// handles as ints. Thread-safe.
//
// Handles are always positive: 0 means "no pointer" and -1 is left free as
// a caller error sentinel; neither is ever issued. The internal counter is
// wider than the int handle and wraps through the positive range skipping
// handles still in use, so a live handle is never reissued.
//
// Storing a pointer that is already registered returns its existing handle
// instead of creating an alias, so removing the handle invalidates every
// copy of it. The registry does not own the pointers: the caller must
// remove a handle (fetch with remove=true, or remove()) before freeing the
// pointee, or a later fetch returns a dangling pointer.
class PointerRegistry {
public:
    static PointerRegistry* shared();

    PointerRegistry();
    PointerRegistry(const PointerRegistry&) = delete;
    PointerRegistry& operator=(const PointerRegistry&) = delete;

    // Returns 0 for nullptr, or if no handle is available.
    int store(void* ptr);
    // Returns nullptr for 0, negative or unknown handles, without
    // inserting anything. With remove=true the handle is also removed;
    // fetching/removing the same handle again returns nullptr/false.
    void* fetch(int ref, bool remove = false);
    bool remove(int ref);

private:
    std::mutex _mutex;
    std::unordered_map<int, void*> _map;
    std::unordered_map<void*, int> _reverseMap;
    std::uint32_t _next;
};

int ptrToInt(void* ptr);
void* intToPtr(int ref, bool remove = false);

} // namespace fallout

#endif /* FALLOUT_POINTER_REGISTRY_H_ */

// Direct host tests for the shared platform code: platform_compat,
// pointer_registry, fps_limiter, audio_engine and movie_lib (against the
// SDL stub in tests/stubs). Covers the audit regression cases: path-length
// boundaries, split/make-path edge cases, registry lifetime, limiter
// clamping, audio format/lock validation, and malformed MVE records.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "audio_engine.h"
#include "fps_limiter.h"
#include "movie_lib.h"
#include "platform_compat.h"
#include "pointer_registry.h"

namespace fs = std::filesystem;
using namespace fallout;

static int g_failures = 0;

#define CHECK(condition)                                                      \
    do {                                                                      \
        if (!(condition)) {                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,      \
                #condition);                                                  \
            g_failures++;                                                     \
        }                                                                     \
    } while (0)

static void checkCompatPaths(const fs::path& root)
{
    // splitpath: dotted directory, UNC, backslashes, null.
    char drive[64], dir[256], fname[256], ext[256];
    compat_splitpath("/a.b/file", drive, dir, fname, ext);
    CHECK(std::string(dir) == "/a.b/");
    CHECK(std::string(fname) == "file");
    CHECK(std::string(ext).empty());

    CHECK(compat_splitpath_s("//my.server/share/dir/file.txt",
        drive, sizeof(drive), dir, sizeof(dir), fname, sizeof(fname), ext, sizeof(ext)));
    CHECK(std::string(drive) == "//my.server/share");
    CHECK(std::string(fname) == "file");
    CHECK(std::string(ext) == ".txt");

    compat_splitpath("C:\\games\\fallout\\master.dat", drive, dir, fname, ext);
    CHECK(std::string(drive) == "C:");
    CHECK(std::string(fname) == "master");
    CHECK(std::string(ext) == ".dat");

    compat_splitpath(nullptr, drive, dir, fname, ext);
    CHECK(drive[0] == '\0' && dir[0] == '\0' && fname[0] == '\0' && ext[0] == '\0');

    // makepath: sized API fails cleanly instead of overflowing.
    char made[COMPAT_MAX_PATH];
    CHECK(compat_makepath_s(made, sizeof(made), "", "/games/fallout/", "master", ".dat"));
    CHECK(std::string(made) == "/games/fallout/master.dat");
    const std::string longDir(300, 'd');
    made[0] = 'x';
    CHECK(!compat_makepath_s(made, sizeof(made), "", longDir.c_str(), "master", ".dat"));
    CHECK(made[0] == '\0');
    CHECK(!compat_makepath_s(nullptr, sizeof(made), "", "/a/", "b", ".c"));
    compat_makepath(made, "", longDir.c_str(), "master", ".dat");
    CHECK(made[0] == '\0'); // legacy form: clean failure, no overflow

    // Long paths (> COMPAT_MAX_PATH) work through the file helpers.
    fs::path deep = root;
    for (int i = 0; i < 8; i++) {
        deep /= std::string(40, static_cast<char>('a' + i));
    }
    CHECK(deep.string().size() > COMPAT_MAX_PATH);
    fs::create_directories(deep.parent_path());
    CHECK(compat_mkdir(deep.string().c_str()) == 0);
    const fs::path file = deep / "save.dat";
    FILE* stream = compat_fopen(file.string().c_str(), "wb");
    CHECK(stream != nullptr);
    if (stream != nullptr) {
        CHECK(std::fwrite("data", 1, 4, stream) == 4);
        CHECK(getFileSize(stream) >= 0);
        CHECK(getFileSize64(stream) >= 0);
        std::fclose(stream);
    }
    const fs::path renamed = deep / "save2.dat";
    CHECK(compat_rename(file.string().c_str(), renamed.string().c_str()) == 0);
    CHECK(compat_remove(renamed.string().c_str()) == 0);

    // Null paths fail cleanly.
    CHECK(compat_mkdir(nullptr) != 0);
    CHECK(compat_fopen(nullptr, "rb") == nullptr);
    CHECK(compat_fopen(file.string().c_str(), nullptr) == nullptr);
    CHECK(compat_remove(nullptr) != 0);
    CHECK(compat_rename(nullptr, "x") != 0);
    CHECK(getFileSize(nullptr) == -1);
    CHECK(getFileSize64(nullptr) == -1);

    // Case-insensitive resolution, all-or-nothing.
    const fs::path mixed = root / "Data" / "Text";
    fs::create_directories(mixed);
    char resolveBuf[512];
    std::snprintf(resolveBuf, sizeof(resolveBuf), "%s",
        (root / "data" / "text").string().c_str());
    CHECK(compat_resolve_path_ex(resolveBuf));
    CHECK(std::string(resolveBuf) == mixed.string());
    std::snprintf(resolveBuf, sizeof(resolveBuf), "%s",
        (root / "data" / "missing").string().c_str());
    const std::string before = resolveBuf;
    CHECK(!compat_resolve_path_ex(resolveBuf));
    CHECK(std::string(resolveBuf) == before); // no partial rewrite

    const uint64_t t0 = compat_timeGetTime64();
    CHECK(compat_timeGetTime64() >= t0);
    CHECK(compat_stricmp(nullptr, "a") < 0);
    CHECK(compat_stricmp("a", nullptr) > 0);
    CHECK(compat_strdup(nullptr) == nullptr);
}

static void checkPointerRegistry()
{
    PointerRegistry registry;
    int a = 0, b = 0;
    CHECK(registry.store(nullptr) == 0);
    const int refA = registry.store(&a);
    const int refB = registry.store(&b);
    CHECK(refA > 0 && refB > 0 && refA != refB);
    CHECK(registry.store(&a) == refA); // no aliases
    CHECK(registry.fetch(refA) == &a);
    CHECK(registry.fetch(0) == nullptr);
    CHECK(registry.fetch(-1) == nullptr);
    CHECK(registry.fetch(123456789) == nullptr); // unknown: no insert
    CHECK(registry.fetch(refA, true) == &a);
    CHECK(registry.fetch(refA) == nullptr); // removed handle stays dead
    CHECK(!registry.remove(refA)); // idempotent
    CHECK(registry.remove(refB));
    CHECK(registry.fetch(refB) == nullptr);

    // Concurrent store/fetch/remove must not race or reissue live handles.
    PointerRegistry shared;
    std::vector<int> storage(64);
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; t++) {
        threads.emplace_back([&shared, &storage, t]() {
            for (int i = 0; i < 200; i++) {
                int* ptr = &storage[(t + i) % storage.size()];
                const int ref = shared.store(ptr);
                if (ref > 0) {
                    shared.fetch(ref);
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
}

static void checkFpsLimiter()
{
    FpsLimiter zero(0); // clamped, no division by zero
    zero.throttle(); // no-op before mark
    zero.mark();
    zero.throttle();
    FpsLimiter huge(100000);
    huge.mark();
    huge.throttle();
    FpsLimiter normal(1000);
    normal.mark();
    normal.throttle();
}

static void checkAudioEngine()
{
    CHECK(audioEngineInit());
    CHECK(audioEngineInit()); // idempotent

    // Invalid formats are rejected.
    CHECK(audioEngineCreateSoundBuffer(4096, 24, 2, 22050) == -1);
    CHECK(audioEngineCreateSoundBuffer(4096, 4, 2, 22050) == -1);
    CHECK(audioEngineCreateSoundBuffer(4096, 16, 0, 22050) == -1);
    CHECK(audioEngineCreateSoundBuffer(4096, 16, 2, 0) == -1);
    CHECK(audioEngineCreateSoundBuffer(4095, 16, 2, 22050) == -1); // not whole frames
    CHECK(audioEngineCreateSoundBuffer(0, 16, 2, 22050) == -1);

    const int buffer = audioEngineCreateSoundBuffer(4096, 16, 2, 22050);
    CHECK(buffer >= 0);
    if (buffer < 0) {
        return;
    }

    // Volume clamps; null out-parameters fail cleanly.
    CHECK(audioEngineSoundBufferSetVolume(buffer, 100000));
    int volume = -1;
    CHECK(audioEngineSoundBufferGetVolume(buffer, &volume));
    CHECK(volume >= 0 && volume <= 128);
    CHECK(!audioEngineSoundBufferGetVolume(buffer, nullptr));
    CHECK(!audioEngineSoundBufferGetStatus(buffer, nullptr));
    unsigned int readPos = 0, writePos = 0;
    CHECK(audioEngineSoundBufferGetCurrentPosition(buffer, &readPos, &writePos));
    CHECK(audioEngineSoundBufferGetCurrentPosition(buffer, nullptr, nullptr));

    // Lock validation: null outputs, double lock, wrong-thread unlock,
    // mismatched unlock ranges, release while locked.
    void* ptr1 = nullptr;
    void* ptr2 = nullptr;
    unsigned int bytes1 = 0, bytes2 = 0;
    CHECK(!audioEngineSoundBufferLock(buffer, 0, 1024, nullptr, &bytes1, &ptr2, &bytes2, 0));
    CHECK(audioEngineSoundBufferLock(buffer, 0, 1024, &ptr1, &bytes1, &ptr2, &bytes2, 0));
    CHECK(ptr1 != nullptr && bytes1 == 1024);
    void* ptr1b = nullptr;
    unsigned int bytes1b = 0;
    CHECK(!audioEngineSoundBufferLock(buffer, 0, 1024, &ptr1b, &bytes1b, nullptr, nullptr, 0));

    bool otherThreadUnlocked = true;
    std::thread other([&]() {
        otherThreadUnlocked = audioEngineSoundBufferUnlock(buffer, ptr1, bytes1, ptr2, bytes2);
    });
    other.join();
    CHECK(!otherThreadUnlocked); // non-owner cannot release the lock

    CHECK(!audioEngineSoundBufferUnlock(buffer, ptr1, bytes1 - 1, ptr2, bytes2));
    CHECK(audioEngineSoundBufferRelease(buffer)); // deferred free, no UAF
    CHECK(audioEngineSoundBufferUnlock(buffer, ptr1, bytes1, ptr2, bytes2));
    CHECK(!audioEngineSoundBufferRelease(buffer)); // already gone

    audioEngineExit();
    audioEngineExit(); // idempotent
    CHECK(audioEngineInit()); // re-init after exit works
    audioEngineExit();
}

// --- Synthetic MVE streams -------------------------------------------------

struct MovieSource {
    std::vector<unsigned char> bytes;
    size_t pos = 0;
};

static bool movieRead(void* handle, void* buffer, int count)
{
    MovieSource* source = static_cast<MovieSource*>(handle);
    if (count < 0 || source->pos + static_cast<size_t>(count) > source->bytes.size()) {
        return false;
    }
    std::memcpy(buffer, source->bytes.data() + source->pos, static_cast<size_t>(count));
    source->pos += static_cast<size_t>(count);
    return true;
}

static void append16(std::vector<unsigned char>& out, uint16_t value)
{
    out.push_back(static_cast<unsigned char>(value & 0xFF));
    out.push_back(static_cast<unsigned char>((value >> 8) & 0xFF));
}

static void append32(std::vector<unsigned char>& out, uint32_t value)
{
    append16(out, static_cast<uint16_t>(value & 0xFFFF));
    append16(out, static_cast<uint16_t>((value >> 16) & 0xFFFF));
}

// Build a movie whose single record contains `chunks` (each: type, version,
// payload), followed by a zero next-record header.
static MovieSource makeMovie(const std::vector<std::vector<unsigned char>>& chunks)
{
    std::vector<unsigned char> record;
    for (const std::vector<unsigned char>& chunk : chunks) {
        record.insert(record.end(), chunk.begin(), chunk.end());
    }

    MovieSource source;
    const char signature[20] = "Interplay MVE File\x1A";
    source.bytes.insert(source.bytes.end(), signature, signature + 20);
    append16(source.bytes, 26);
    append16(source.bytes, 256);
    append16(source.bytes, 4403); // checksum field
    append32(source.bytes, static_cast<uint32_t>(record.size())); // first record header
    source.bytes.insert(source.bytes.end(), record.begin(), record.end());
    append32(source.bytes, 0); // next record header
    return source;
}

static std::vector<unsigned char> chunk(int type, int version,
    const std::vector<unsigned char>& payload)
{
    std::vector<unsigned char> out;
    append32(out, static_cast<uint32_t>(payload.size())
        | (static_cast<uint32_t>(type) << 16)
        | (static_cast<uint32_t>(version) << 24));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

static std::vector<unsigned char> fields16(std::initializer_list<uint16_t> values)
{
    std::vector<unsigned char> out;
    for (uint16_t value : values) {
        append16(out, value);
    }
    return out;
}

static int prepAndStep(MovieSource& source)
{
    movieLibSetReadProc(movieRead);
    if (_MVE_rmPrepMovie(&source, 0, 0, 0) != 0) {
        return -100;
    }
    const int result = _MVE_rmStepMovie();
    _MVE_rmEndMovie();
    return result;
}

static void checkMovieLib()
{
    movieLibSetMemoryProcs(
        [](size_t size) -> void* { return std::malloc(size); },
        [](void* ptr) { std::free(ptr); });
    _MVE_sfSVGA(640, 480, 0, 0, 0, 0, 1, 0, 0);

    // End-of-stream chunk: clean -1, and stepping again stays -1.
    {
        MovieSource source = makeMovie({ chunk(0, 0, {}) });
        movieLibSetReadProc(movieRead);
        CHECK(_MVE_rmPrepMovie(&source, 0, 0, 0) == 0);
        CHECK(_MVE_rmStepMovie() == -1);
        CHECK(_MVE_rmStepMovie() == -1);
    }

    // Bad signature / invalid track are rejected at prep.
    {
        MovieSource source = makeMovie({ chunk(0, 0, {}) });
        source.bytes[0] = 'X';
        movieLibSetReadProc(movieRead);
        CHECK(_MVE_rmPrepMovie(&source, 0, 0, 0) != 0);
        MovieSource good = makeMovie({ chunk(0, 0, {}) });
        CHECK(_MVE_rmPrepMovie(&good, 0, 0, 16) != 0);
        CHECK(_MVE_rmPrepMovie(nullptr, 0, 0, 0) != 0);
    }

    // Chunk length running past the record: rejected, not read past.
    {
        std::vector<unsigned char> bad;
        append32(bad, 0xFFF0u | (10u << 16)); // type 10, huge length
        MovieSource source = makeMovie({ bad });
        CHECK(prepAndStep(source) < 0);
    }

    // Palette load past entry 256, and synth palette with count 1.
    {
        std::vector<unsigned char> payload = fields16({ 250, 100 });
        payload.resize(4 + 300, 0x40);
        MovieSource source = makeMovie({ chunk(12, 0, payload), chunk(0, 0, {}) });
        CHECK(prepAndStep(source) < 0);
    }
    {
        MovieSource source = makeMovie({
            chunk(11, 0, fields16({ 0, 1, 0, 0, 128, 128 })), chunk(0, 0, {}) });
        CHECK(prepAndStep(source) < 0);
    }
    {
        // Valid palette load then end.
        std::vector<unsigned char> payload = fields16({ 0, 16 });
        payload.resize(4 + 48, 0x20);
        MovieSource source = makeMovie({ chunk(12, 0, payload), chunk(0, 0, {}) });
        CHECK(prepAndStep(source) == -1);
    }

    // Video chunk without config/code map; audio chunk declaring more
    // bytes than the record holds; unknown chunk skipped safely.
    {
        MovieSource source = makeMovie({
            chunk(17, 3, fields16({ 0, 0, 0, 0, 2, 1, 0 })), chunk(0, 0, {}) });
        CHECK(prepAndStep(source) < 0);
    }
    {
        std::vector<unsigned char> payload = fields16({ 0, 1, 60000 });
        payload.resize(6 + 16, 0);
        MovieSource source = makeMovie({ chunk(8, 0, payload), chunk(0, 0, {}) });
        CHECK(prepAndStep(source) < 0);
    }
    {
        MovieSource source = makeMovie({
            chunk(99, 0, fields16({ 1, 2, 3 })), chunk(0, 0, {}) });
        CHECK(prepAndStep(source) == -1);
    }

    // Zero-length unknown chunks cannot spin forever: the record bounds
    // the loop and the end chunk terminates it.
    {
        std::vector<std::vector<unsigned char>> chunks;
        for (int i = 0; i < 100; i++) {
            chunks.push_back(chunk(10, 0, {}));
        }
        chunks.push_back(chunk(0, 0, {}));
        MovieSource source = makeMovie(chunks);
        CHECK(prepAndStep(source) == -1);
    }

    _MVE_ReleaseMem();
}

int main()
{
    std::random_device random;
    const fs::path root = fs::temp_directory_path()
        / ("vaultos-platform-tests-" + std::to_string(random()));
    std::error_code ec;
    fs::create_directories(root, ec);

    checkCompatPaths(root);
    checkPointerRegistry();
    checkFpsLimiter();
    checkAudioEngine();
    checkMovieLib();

    fs::remove_all(root, ec);

    if (g_failures != 0) {
        std::fprintf(stderr, "%d platform check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("All platform checks passed\n");
    return 0;
}

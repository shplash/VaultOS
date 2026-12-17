#include "platform_compat.h"

#include <errno.h>
#include <limits.h>
#include <string.h>

#include <limits>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#include <timeapi.h>
#else
#include <chrono>
#endif

#include <SDL.h>

namespace fallout {

namespace {

bool isSeparator(char ch)
{
    return ch == '/' || ch == '\\';
}

bool isDriveLetter(char ch)
{
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
}

// Copies src[0..length) into a destination of destSize bytes, always
// NUL-terminating when destSize is non-zero. A null destination means the
// component was not requested and always "fits". Returns true only if the
// component fitted in full.
bool copyComponent(char* dest, size_t destSize, const char* src, size_t length)
{
    if (dest == NULL) {
        return true;
    }
    if (destSize == 0) {
        return length == 0;
    }
    size_t copied = length < destSize - 1 ? length : destSize - 1;
    memcpy(dest, src, copied);
    dest[copied] = '\0';
    return copied == length;
}

void convertBackslashes(std::string& path)
{
#ifndef _WIN32
    for (char& ch : path) {
        if (ch == '\\') {
            ch = '/';
        }
    }
#else
    (void)path;
#endif
}

#ifndef _WIN32
// Case-insensitive component resolution. `path` must already use '/'
// separators. Components are rewritten in place (length-preserving) to the
// case found on disk, stopping at the first component that cannot be
// resolved. Returns true if every component resolved. If requireFullMatch
// is set and resolution stops early, the original path is restored, so the
// caller never sees a partially rewritten path.
bool resolvePathComponents(std::string& path, bool requireFullMatch)
{
    const std::string original = path;
    const bool absolute = !path.empty() && path[0] == '/';
    std::string dirPath = absolute ? "/" : ".";

    size_t pos = 0;
    while (pos < path.size()) {
        // Skip separators (leading, repeated and trailing).
        while (pos < path.size() && path[pos] == '/') {
            pos++;
        }
        if (pos >= path.size()) {
            break;
        }
        size_t componentEnd = path.find('/', pos);
        if (componentEnd == std::string::npos) {
            componentEnd = path.size();
        }
        const size_t componentLength = componentEnd - pos;
        const bool isDotComponent = (componentLength == 1 && path[pos] == '.')
            || (componentLength == 2 && path[pos] == '.' && path[pos + 1] == '.');

        if (!isDotComponent) {
            DIR* dir = opendir(dirPath.c_str());
            if (dir == NULL) {
                if (requireFullMatch) {
                    path = original;
                }
                return false;
            }

            std::string match;
            bool exactMatch = false;
            bool ambiguous = false;
            struct dirent* entry;
            while ((entry = readdir(dir)) != NULL) {
                const size_t entryLength = strlen(entry->d_name);
                if (entryLength != componentLength) {
                    continue;
                }
                if (memcmp(path.c_str() + pos, entry->d_name, componentLength) == 0) {
                    match = entry->d_name;
                    exactMatch = true;
                    break;
                }
                if (compat_strnicmp(path.c_str() + pos, entry->d_name, componentLength) == 0) {
                    if (!match.empty() && match != entry->d_name) {
                        ambiguous = true;
                    } else {
                        match = entry->d_name;
                    }
                }
            }
            closedir(dir);

            if (match.empty() || (ambiguous && !exactMatch)) {
                if (requireFullMatch) {
                    path = original;
                }
                return false;
            }

            // Same length by construction, so this never shifts the rest
            // of the path.
            path.replace(pos, componentLength, match);
        }

        // The directory to scan for the next component is the path prefix
        // up to and including this one. Going through the OS like this is
        // what makes "." and ".." components traverse correctly.
        dirPath = path.substr(0, componentEnd);
        if (dirPath.empty()) {
            dirPath = ".";
        }
        pos = componentEnd;
    }

    return true;
}
#endif // !_WIN32

// Converts a caller-supplied path to the native form used for filesystem
// calls: backslashes become '/', and the existing prefix is resolved
// case-insensitively. Resolving only the existing prefix (rather than
// requiring a full match) is deliberate: it is what lets file creation
// succeed inside a directory whose case differs from the requested path.
// The buffer is dynamically sized, so paths of any length are accepted.
bool makeNativePath(const char* path, std::string& nativePath)
{
    if (path == NULL) {
        errno = EINVAL;
        return false;
    }
    nativePath = path;
    convertBackslashes(nativePath);
#ifndef _WIN32
    const int savedErrno = errno;
    resolvePathComponents(nativePath, false);
    errno = savedErrno;
#endif
    return true;
}

std::string joinPathComponents(const char* drive, const char* dir, const char* fname, const char* ext)
{
    std::string result;
    // A separator owed between the previous component and the next one. It
    // is only materialised if the next component does not already start
    // with a separator, and it is kept as a trailing separator if nothing
    // follows (matching the original implementation's behaviour).
    bool pendingSeparator = false;
    char pendingSeparatorChar = '/';

    const auto appendComponent = [&result, &pendingSeparator, &pendingSeparatorChar](const char* component) {
        if (pendingSeparator && !isSeparator(component[0])) {
            result += pendingSeparatorChar;
        }
        pendingSeparator = false;
        result += component;
    };
    const auto noteTrailingSeparator = [&result, &pendingSeparator, &pendingSeparatorChar](const char* component) {
        const size_t length = strlen(component);
        pendingSeparator = true;
        pendingSeparatorChar = '/';
        if (length > 0 && isSeparator(component[length - 1])) {
            pendingSeparatorChar = component[length - 1];
            result.pop_back();
        }
    };

    if (drive != NULL && drive[0] != '\0') {
        result += drive;
        noteTrailingSeparator(drive);
    }

    if (dir != NULL && dir[0] != '\0') {
        appendComponent(dir);
        noteTrailingSeparator(dir);
    }

    if (fname != NULL && fname[0] != '\0') {
        appendComponent(fname);
    }

    if (ext != NULL && ext[0] != '\0') {
        if (pendingSeparator) {
            result += pendingSeparatorChar;
            pendingSeparator = false;
        }
        if (ext[0] != '.') {
            result += '.';
        }
        result += ext;
    }

    if (pendingSeparator) {
        result += pendingSeparatorChar;
    }

    return result;
}

long narrowToLong(int64_t value)
{
    if (value > LONG_MAX) {
        errno = EOVERFLOW;
        return -1;
    }
    return static_cast<long>(value);
}

} // namespace

int compat_stricmp(const char* string1, const char* string2)
{
    if (string1 == NULL || string2 == NULL) {
        if (string1 == string2) {
            return 0;
        }
        return string1 == NULL ? -1 : 1;
    }
    return SDL_strcasecmp(string1, string2);
}

int compat_strnicmp(const char* string1, const char* string2, size_t size)
{
    if (size == 0) {
        return 0;
    }
    if (string1 == NULL || string2 == NULL) {
        if (string1 == string2) {
            return 0;
        }
        return string1 == NULL ? -1 : 1;
    }
    return SDL_strncasecmp(string1, string2, size);
}

char* compat_strupr(char* string)
{
    if (string == NULL) {
        return NULL;
    }
    return SDL_strupr(string);
}

char* compat_strlwr(char* string)
{
    if (string == NULL) {
        return NULL;
    }
    return SDL_strlwr(string);
}

char* compat_itoa(int value, char* buffer, int radix)
{
    if (buffer == NULL || radix < 2 || radix > 36) {
        return NULL;
    }
    return SDL_itoa(value, buffer, radix);
}

bool compat_splitpath_s(const char* path,
    char* drive, size_t driveSize,
    char* dir, size_t dirSize,
    char* fname, size_t fnameSize,
    char* ext, size_t extSize)
{
    if (path == NULL) {
        copyComponent(drive, driveSize, "", 0);
        copyComponent(dir, dirSize, "", 0);
        copyComponent(fname, fnameSize, "", 0);
        copyComponent(ext, extSize, "", 0);
        errno = EINVAL;
        return false;
    }

    const std::string fullPath(path);
    const size_t length = fullPath.size();

    // Drive component: a UNC "//server/share" prefix or a "C:" prefix.
    size_t driveEnd = 0;
    if (length > 2 && isSeparator(fullPath[0]) && isSeparator(fullPath[1]) && !isSeparator(fullPath[2])) {
        const size_t serverEnd = fullPath.find_first_of("/\\", 2);
        if (serverEnd == std::string::npos) {
            // "//server" with no share.
            driveEnd = length;
        } else if (serverEnd + 1 >= length || isSeparator(fullPath[serverEnd + 1])) {
            // "//server/" or "//server//...": no share component, so the
            // drive is just the server and the rest is the directory.
            driveEnd = serverEnd;
        } else {
            const size_t shareEnd = fullPath.find_first_of("/\\", serverEnd + 1);
            driveEnd = shareEnd == std::string::npos ? length : shareEnd;
        }
    } else if (length >= 2 && isDriveLetter(fullPath[0]) && fullPath[1] == ':') {
        driveEnd = 2;
    }

    // Directory component: up to and including the last separator after the
    // drive. The file name is whatever follows it.
    size_t dirEnd = driveEnd;
    for (size_t i = driveEnd; i < length; i++) {
        if (isSeparator(fullPath[i])) {
            dirEnd = i + 1;
        }
    }
    const size_t fnameStart = dirEnd;

    // Extension: the last dot in the final component only, so dots in
    // directory names ("/a.b/file") are not mistaken for an extension.
    // "." and ".." have no extension.
    size_t extStart = length;
    const size_t fnameLength = length - fnameStart;
    const bool isDotComponent = (fnameLength == 1 && fullPath[fnameStart] == '.')
        || (fnameLength == 2 && fullPath[fnameStart] == '.' && fullPath[fnameStart + 1] == '.');
    if (!isDotComponent) {
        for (size_t i = fnameStart; i < length; i++) {
            if (fullPath[i] == '.') {
                extStart = i;
            }
        }
    }

    bool fits = true;
    fits = copyComponent(drive, driveSize, fullPath.c_str(), driveEnd) && fits;
    fits = copyComponent(dir, dirSize, fullPath.c_str() + driveEnd, dirEnd - driveEnd) && fits;
    fits = copyComponent(fname, fnameSize, fullPath.c_str() + fnameStart, extStart - fnameStart) && fits;
    fits = copyComponent(ext, extSize, fullPath.c_str() + extStart, length - extStart) && fits;
    return fits;
}

void compat_splitpath(const char* path, char* drive, char* dir, char* fname, char* ext)
{
    compat_splitpath_s(path,
        drive, COMPAT_MAX_DRIVE,
        dir, COMPAT_MAX_DIR,
        fname, COMPAT_MAX_FNAME,
        ext, COMPAT_MAX_EXT);
}

bool compat_makepath_s(char* path, size_t pathSize, const char* drive, const char* dir, const char* fname, const char* ext)
{
    if (path == NULL || pathSize == 0) {
        errno = EINVAL;
        return false;
    }

    const std::string joined = joinPathComponents(drive, dir, fname, ext);
    if (joined.size() >= pathSize) {
        path[0] = '\0';
        errno = ENAMETOOLONG;
        return false;
    }

    memcpy(path, joined.c_str(), joined.size() + 1);
    return true;
}

void compat_makepath(char* path, const char* drive, const char* dir, const char* fname, const char* ext)
{
    if (path == NULL) {
        return;
    }
    // The legacy destination is assumed to be COMPAT_MAX_PATH bytes. A
    // result that does not fit fails cleanly as an empty path (see
    // compat_makepath_s) instead of overflowing the caller's buffer.
    compat_makepath_s(path, COMPAT_MAX_PATH, drive, dir, fname, ext);
}

int64_t compat_read64(int fileHandle, void* buf, size_t size)
{
    if (size > 0 && buf == NULL) {
        errno = EINVAL;
        return -1;
    }
#ifdef _WIN32
    if (size > INT_MAX) {
        size = INT_MAX;
    }
    return _read(fileHandle, buf, static_cast<unsigned int>(size));
#else
    if (size > static_cast<size_t>(SSIZE_MAX)) {
        size = static_cast<size_t>(SSIZE_MAX);
    }
    return static_cast<int64_t>(read(fileHandle, buf, size));
#endif
}

int64_t compat_write64(int fileHandle, const void* buf, size_t size)
{
    if (size > 0 && buf == NULL) {
        errno = EINVAL;
        return -1;
    }
#ifdef _WIN32
    if (size > INT_MAX) {
        size = INT_MAX;
    }
    return _write(fileHandle, buf, static_cast<unsigned int>(size));
#else
    if (size > static_cast<size_t>(SSIZE_MAX)) {
        size = static_cast<size_t>(SSIZE_MAX);
    }
    return static_cast<int64_t>(write(fileHandle, buf, size));
#endif
}

int compat_read(int fileHandle, void* buf, unsigned int size)
{
    // Cap the request so the result always fits in the legacy int return;
    // a short read is a normal result for callers to handle.
    if (size > INT_MAX) {
        size = INT_MAX;
    }
    return static_cast<int>(compat_read64(fileHandle, buf, size));
}

int compat_write(int fileHandle, const void* buf, unsigned int size)
{
    if (size > INT_MAX) {
        size = INT_MAX;
    }
    return static_cast<int>(compat_write64(fileHandle, buf, size));
}

int64_t compat_lseek64(int fileHandle, int64_t offset, int origin)
{
    if (origin != SEEK_SET && origin != SEEK_CUR && origin != SEEK_END) {
        errno = EINVAL;
        return -1;
    }
#ifdef _WIN32
    return _lseeki64(fileHandle, offset, origin);
#else
    if (offset < static_cast<int64_t>(std::numeric_limits<off_t>::min())
        || offset > static_cast<int64_t>(std::numeric_limits<off_t>::max())) {
        errno = EINVAL;
        return -1;
    }
    const off_t result = lseek(fileHandle, static_cast<off_t>(offset), origin);
    if (result == static_cast<off_t>(-1)) {
        return -1;
    }
    return static_cast<int64_t>(result);
#endif
}

int64_t compat_tell64(int fileHandle)
{
    return compat_lseek64(fileHandle, 0, SEEK_CUR);
}

long compat_lseek(int fileHandle, long offset, int origin)
{
    const int64_t result = compat_lseek64(fileHandle, offset, origin);
    if (result < 0) {
        return -1;
    }
    return narrowToLong(result);
}

long compat_tell(int fileHandle)
{
    const int64_t result = compat_tell64(fileHandle);
    if (result < 0) {
        return -1;
    }
    return narrowToLong(result);
}

int64_t compat_filelength64(int fd)
{
#ifdef _WIN32
    struct __stat64 st;
    if (_fstat64(fd, &st) != 0) {
        return -1;
    }
    if ((st.st_mode & _S_IFMT) == _S_IFREG) {
        return st.st_size;
    }
#else
    struct stat st;
    if (fstat(fd, &st) != 0) {
        return -1;
    }
    if (S_ISREG(st.st_mode)) {
        return static_cast<int64_t>(st.st_size);
    }
#endif

    // Non-regular file: fall back to seeking, with checked errors and the
    // original position restored.
    const int64_t originalOffset = compat_lseek64(fd, 0, SEEK_CUR);
    if (originalOffset < 0) {
        return -1;
    }
    const int64_t fileSize = compat_lseek64(fd, 0, SEEK_END);
    const int seekErrno = errno;
    if (compat_lseek64(fd, originalOffset, SEEK_SET) < 0) {
        return -1;
    }
    if (fileSize < 0) {
        errno = seekErrno;
        return -1;
    }
    return fileSize;
}

long compat_filelength(int fd)
{
    const int64_t result = compat_filelength64(fd);
    if (result < 0) {
        return -1;
    }
    return narrowToLong(result);
}

int compat_mkdir(const char* path)
{
    std::string nativePath;
    if (!makeNativePath(path, nativePath)) {
        return -1;
    }
#ifdef _WIN32
    return mkdir(nativePath.c_str());
#else
    return mkdir(nativePath.c_str(), 0755);
#endif
}

uint64_t compat_timeGetTime64()
{
#ifdef _WIN32
    return static_cast<uint64_t>(GetTickCount64());
#else
    // Function-local static: initialised exactly once, thread-safely.
    static const auto start = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count());
#endif
}

unsigned int compat_timeGetTime()
{
#ifdef _WIN32
    return timeGetTime();
#else
    // Deliberately the low 32 bits of the 64-bit clock: this wraps every
    // ~49.7 days, exactly as the legacy contract (and movie sync's
    // arithmetic) expects. New code should use compat_timeGetTime64().
    return static_cast<unsigned int>(compat_timeGetTime64() & 0xFFFFFFFFu);
#endif
}

FILE* compat_fopen(const char* path, const char* mode)
{
    if (mode == NULL) {
        errno = EINVAL;
        return NULL;
    }
    std::string nativePath;
    if (!makeNativePath(path, nativePath)) {
        return NULL;
    }
    return fopen(nativePath.c_str(), mode);
}

int compat_remove(const char* path)
{
    std::string nativePath;
    if (!makeNativePath(path, nativePath)) {
        return -1;
    }
    return remove(nativePath.c_str());
}

int compat_rename(const char* oldFileName, const char* newFileName)
{
    std::string nativeOldFileName;
    if (!makeNativePath(oldFileName, nativeOldFileName)) {
        return -1;
    }
    std::string nativeNewFileName;
    if (!makeNativePath(newFileName, nativeNewFileName)) {
        return -1;
    }
    return rename(nativeOldFileName.c_str(), nativeNewFileName.c_str());
}

void compat_windows_path_to_native(char* path)
{
    if (path == NULL) {
        return;
    }
#ifndef _WIN32
    for (char* pch = path; *pch != '\0'; pch++) {
        if (*pch == '\\') {
            *pch = '/';
        }
    }
#endif
}

bool compat_resolve_path_ex(char* path)
{
    if (path == NULL) {
        return false;
    }
#ifdef _WIN32
    return true;
#else
    const int savedErrno = errno;
    std::string resolved(path);
    convertBackslashes(resolved);
    const bool fullyResolved = resolvePathComponents(resolved, true);
    // Length-preserving by construction (separator conversion and
    // same-length case rewrites), so this fits the caller's buffer.
    memcpy(path, resolved.c_str(), resolved.size() + 1);
    errno = savedErrno;
    return fullyResolved;
#endif
}

void compat_resolve_path(char* path)
{
    compat_resolve_path_ex(path);
}

char* compat_strdup(const char* string)
{
    if (string == NULL) {
        return NULL;
    }
    return SDL_strdup(string);
}

int64_t getFileSize64(FILE* stream)
{
    if (stream == NULL) {
        errno = EINVAL;
        return -1;
    }

#ifdef _WIN32
    const int fd = _fileno(stream);
#else
    const int fd = fileno(stream);
#endif
    if (fd >= 0) {
        // fstat() on the descriptor: no seeking, so the stream position is
        // undisturbed. Callers must fflush() first if they have buffered
        // writes they want counted.
        return compat_filelength64(fd);
    }

    // No descriptor (e.g. a memory stream): seek with checked errors and
    // restore the original position.
#ifdef _WIN32
    const int64_t originalOffset = _ftelli64(stream);
    if (originalOffset < 0) {
        return -1;
    }
    if (_fseeki64(stream, 0, SEEK_END) != 0) {
        return -1;
    }
    const int64_t fileSize = _ftelli64(stream);
    const int seekErrno = errno;
    if (_fseeki64(stream, originalOffset, SEEK_SET) != 0) {
        return -1;
    }
#else
    const off_t originalOffset = ftello(stream);
    if (originalOffset < 0) {
        return -1;
    }
    if (fseeko(stream, 0, SEEK_END) != 0) {
        return -1;
    }
    const int64_t fileSize = static_cast<int64_t>(ftello(stream));
    const int seekErrno = errno;
    if (fseeko(stream, originalOffset, SEEK_SET) != 0) {
        return -1;
    }
#endif
    if (fileSize < 0) {
        errno = seekErrno;
        return -1;
    }
    return fileSize;
}

long getFileSize(FILE* stream)
{
    const int64_t result = getFileSize64(stream);
    if (result < 0) {
        return -1;
    }
    return narrowToLong(result);
}

} // namespace fallout

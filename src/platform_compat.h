#ifndef FALLOUT_PLATFORM_COMPAT_H_
#define FALLOUT_PLATFORM_COMPAT_H_

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

namespace fallout {

// TODO: This is compatibility cross-platform layer. Designed to have minimal
// impact on the codebase. Remove once it's no longer needed.

// A naive cross-platform MAX_PATH/PATH_MAX/MAX_PATH drop-in replacement.
//
// TODO: Remove when we migrate to use std::filesystem::path or std::string to
// represent paths across the codebase.
//
// COMPAT_MAX_PATH is only the size legacy compat_makepath() assumes for its
// destination (see below). It is not a limit on paths accepted by
// compat_fopen()/compat_mkdir()/compat_remove()/compat_rename(), which use
// dynamically sized buffers internally.
#define COMPAT_MAX_PATH 260

// Assumed destination sizes for the legacy compat_splitpath() outputs.
#define COMPAT_MAX_DRIVE 3
#define COMPAT_MAX_DIR 256
#define COMPAT_MAX_FNAME 256
#define COMPAT_MAX_EXT 256

// SDL string wrappers. All are null-safe: a null string sorts before any
// non-null string in the comparisons (two nulls compare equal, and
// compat_strnicmp with size 0 always returns 0); the mutating/conversion
// helpers return NULL for a null input. compat_itoa also returns NULL for a
// radix outside [2, 36].
int compat_stricmp(const char* string1, const char* string2);
int compat_strnicmp(const char* string1, const char* string2, size_t size);
char* compat_strupr(char* string);
char* compat_strlwr(char* string);
char* compat_itoa(int value, char* buffer, int radix);

// Splits a path into drive/dir/fname/ext components. Both '/' and '\\' are
// recognised as separators and are preserved as-is in the output.
//
//   drive: "C:" for a Windows drive prefix, "//server/share" (with the
//          separators as written) for a UNC path, otherwise "".
//   dir:   everything between the drive and the final component, including
//          a trailing separator if present (e.g. "/a.b/" for "/a.b/file").
//   fname: the final component without its extension. "." and ".." are
//          treated as file names with no extension.
//   ext:   the last '.' in the final component and everything after it
//          (e.g. ".dat"), or "" if the final component has no dot. Dots in
//          directory components never start an extension. A leading dot
//          counts, so ".hidden" splits into fname "" and ext ".hidden".
//
// Any output may be NULL if that component is not wanted. A null path sets
// every requested output to "".
//
// compat_splitpath_s() takes an explicit size for each output buffer (the
// size is ignored for NULL outputs). Requested outputs are always
// NUL-terminated when their size is non-zero, truncating the component if
// needed. It returns true only if the path was non-null and every requested
// component fitted in full.
//
// compat_splitpath() is the legacy form: it assumes the outputs are
// COMPAT_MAX_DRIVE/COMPAT_MAX_DIR/COMPAT_MAX_FNAME/COMPAT_MAX_EXT bytes and
// silently truncates longer components. In particular a UNC drive does not
// fit in COMPAT_MAX_DRIVE bytes, so use compat_splitpath_s() with a larger
// drive buffer for UNC paths.
bool compat_splitpath_s(const char* path,
    char* drive, size_t driveSize,
    char* dir, size_t dirSize,
    char* fname, size_t fnameSize,
    char* ext, size_t extSize);
void compat_splitpath(const char* path, char* drive, char* dir, char* fname, char* ext);

// Joins drive/dir/fname/ext components (any of which may be NULL or empty)
// into a path, inserting a '/' separator between components where one is
// missing and a '.' before ext where one is missing. Separators already
// present at component boundaries are preserved and not duplicated. With no
// fname, a trailing separator from drive/dir is kept (so joining just a
// directory yields a directory path ending in a separator).
//
// compat_makepath_s() writes to a destination of pathSize bytes and returns
// true on success. On failure (null/zero-size destination, or a result that
// does not fit) it returns false, sets errno (EINVAL or ENAMETOOLONG), and
// leaves the destination as an empty string if it is writable at all; it
// never writes a truncated path that could name the wrong file.
//
// compat_makepath() is the legacy form: it assumes the destination is
// COMPAT_MAX_PATH bytes. If the joined path does not fit, the destination is
// set to "" instead of overflowing or truncating. A null destination is a
// no-op.
bool compat_makepath_s(char* path, size_t pathSize, const char* drive, const char* dir, const char* fname, const char* ext);
void compat_makepath(char* path, const char* drive, const char* dir, const char* fname, const char* ext);

// File descriptor I/O. The *64 forms return the full ssize_t/off_t result
// (capped only by the platform call itself) and report errors as -1 with
// errno set; a null buffer with a non-zero size is EINVAL. The legacy forms
// keep their original int/long signatures: reads/writes are capped at
// INT_MAX bytes per call (a short count is a normal result), and the seek
// forms return -1 with errno EOVERFLOW if the resulting position does not
// fit in a long (the seek itself has still been performed).
int64_t compat_read64(int fileHandle, void* buf, size_t size);
int64_t compat_write64(int fileHandle, const void* buf, size_t size);
int64_t compat_lseek64(int fileHandle, int64_t offset, int origin);
int64_t compat_tell64(int fileHandle);
int compat_read(int fileHandle, void* buf, unsigned int size);
int compat_write(int fileHandle, const void* buf, unsigned int size);
long compat_lseek(int fileHandle, long offset, int origin);
long compat_tell(int fileHandle);

// Size of a regular file, obtained with fstat() so the file position is not
// disturbed and the call is safe to make while another thread uses the same
// descriptor/stream. Non-regular files fall back to seek-to-end with the
// position saved and restored. Returns -1 with errno set on error (EINVAL
// for a null stream). getFileSize() callers with buffered-but-unflushed
// writes must fflush() first: the size comes from the descriptor, so
// pending stdio output is not counted.
int64_t compat_filelength64(int fd);
int64_t getFileSize64(FILE* stream);
long compat_filelength(int fd);
long getFileSize(FILE* stream);

// Path-taking file operations. Paths of any length are accepted (the
// internal buffer is dynamically sized). Backslashes are converted to '/'
// and existing components are matched case-insensitively against the
// filesystem (see compat_resolve_path), including the parent directory of a
// file being created, so creating "DATA/newfile" works when the directory
// on disk is "data". A null path (or null mode for compat_fopen) fails
// cleanly with errno EINVAL.
int compat_mkdir(const char* path);
FILE* compat_fopen(const char* path, const char* mode);
int compat_remove(const char* path);
int compat_rename(const char* oldFileName, const char* newFileName);

// Milliseconds from a monotonic clock. The epoch is unspecified (first call
// on non-Windows platforms) and only differences between readings are
// meaningful. compat_timeGetTime() is the legacy 32-bit form and wraps
// every ~49.7 days; callers doing deadline arithmetic should either use
// unsigned subtraction (valid for intervals well under the wrap period) or
// migrate to compat_timeGetTime64(), which does not wrap in practice. On
// non-Windows platforms both share an epoch and the 32-bit value is the low
// half of the 64-bit one; on Windows they use timeGetTime() and
// GetTickCount64() respectively, so do not mix readings from the two.
unsigned int compat_timeGetTime();
uint64_t compat_timeGetTime64();

// Converts '\\' separators to '/' in place (non-Windows only). Null-safe.
void compat_windows_path_to_native(char* path);

// Rewrites each component of a path to the case used on disk, matching
// components case-insensitively, so Windows-style paths work on
// case-sensitive filesystems. Backslashes are converted to '/' first
// (non-Windows only). The rewrite is length-preserving and in place.
//
// Semantics:
//   - Empty paths, "/" (or only separators), "." and ".." components, and
//     empty components from repeated/trailing separators are left as-is
//     and count as resolved; traversal continues through "." and "..".
//   - An exact-case match is always preferred. If several entries differ
//     only by case and none matches exactly, the component is ambiguous
//     and resolution fails rather than picking one arbitrarily.
//   - compat_resolve_path() is all-or-nothing for the case rewrite: if any
//     component cannot be resolved (missing, ambiguous, or a non-directory
//     in the middle of the path), the path keeps its original case. The
//     backslash-to-'/' conversion is still applied. (The file operations
//     above use an internal variant that resolves as much of the existing
//     prefix as possible, which is what file creation needs.)
//   - compat_resolve_path_ex() is the same, but reports whether the whole
//     path resolved. It returns false for a null path. On Windows, where
//     the filesystem is case-insensitive, both are no-ops and the _ex form
//     returns true for any non-null path.
//
// Resolution is inherently racy (entries can change between the directory
// scan and the subsequent open); it only fixes up case, it is not a
// security boundary.
void compat_resolve_path(char* path);
bool compat_resolve_path_ex(char* path);

char* compat_strdup(const char* string);

} // namespace fallout

#endif /* FALLOUT_PLATFORM_COMPAT_H_ */

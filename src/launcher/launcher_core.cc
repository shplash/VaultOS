#include "launcher/launcher.h"
#include "launcher/launcher_archive.h"
#include "launcher/launcher_disc.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <zlib.h>

namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------

std::atomic<uint64_t> g_progress_done { 0 };
std::atomic<uint64_t> g_progress_total { 0 };

std::atomic<int64_t> g_pack_bytes[LAUNCHER_LANGUAGE_SPANISH + 1];
std::atomic<int64_t> g_pack_largest { 0 };

// One mutating operation at a time. The status, error and progress globals
// describe that operation, and two installs sharing a Documents folder could
// journal each other's files, so a second caller is refused rather than
// queued behind a minutes-long extraction it did not ask to wait for.
std::mutex g_operation_mutex;

struct OperationGuard {
    std::unique_lock<std::mutex> lock;
    bool locked = false;
    OperationGuard() : lock(g_operation_mutex, std::try_to_lock), locked(lock.owns_lock()) {}
};

std::mutex g_message_mutex;
std::string g_status;
std::string g_error;

void set_status(const std::string& status)
{
    std::lock_guard<std::mutex> lock(g_message_mutex);
    g_status = status;
}

void set_error(const std::string& error)
{
    std::lock_guard<std::mutex> lock(g_message_mutex);
    g_error = error;
}

void clear_messages()
{
    std::lock_guard<std::mutex> lock(g_message_mutex);
    g_status.clear();
    g_error.clear();
}

std::string copy_message(const std::string& message)
{
    std::lock_guard<std::mutex> lock(g_message_mutex);
    return message;
}

// The message of the failure that just happened, for a report that adds to it.
std::string last_error_text()
{
    std::lock_guard<std::mutex> lock(g_message_mutex);
    return g_error;
}

bool fail(const std::string& error)
{
    set_error(error);
    return false;
}

std::string lower_ascii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string upper_ascii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return value;
}

std::string quote(const std::string& value)
{
    return "'" + value + "'";
}

// A key under which two names that a case-insensitive, Unicode-normalising
// filesystem would treat as one file compare equal: ASCII and Latin-1 letters
// fold to their base letter, combining marks are dropped, full-width forms
// fold to ASCII, and a trailing dot or space in a component (which some
// filesystems strip) is ignored. This is deliberately conservative: it may
// refuse two names a case-sensitive volume could hold apart, which is the
// safe direction for an archive that will land on APFS.
std::string collision_key(const std::string& name)
{
    std::string key;
    size_t index = 0;
    while (index < name.size()) {
        const unsigned char lead = static_cast<unsigned char>(name[index]);
        uint32_t code = lead;
        size_t length = 1;
        if (lead >= 0xC2 && lead <= 0xDF && index + 1 < name.size()
            && (static_cast<unsigned char>(name[index + 1]) & 0xC0) == 0x80) {
            code = ((lead & 0x1F) << 6) | (static_cast<unsigned char>(name[index + 1]) & 0x3F);
            length = 2;
        } else if (lead >= 0xE0 && lead <= 0xEF && index + 2 < name.size()
            && (static_cast<unsigned char>(name[index + 1]) & 0xC0) == 0x80
            && (static_cast<unsigned char>(name[index + 2]) & 0xC0) == 0x80) {
            code = ((lead & 0x0F) << 12)
                | ((static_cast<unsigned char>(name[index + 1]) & 0x3F) << 6)
                | (static_cast<unsigned char>(name[index + 2]) & 0x3F);
            length = 3;
        } else if (lead >= 0xF0 && lead <= 0xF4 && index + 3 < name.size()) {
            code = lead; // astral characters are kept as their raw bytes
            length = 1;
        }
        index += length;

        if (code >= 0x0300 && code <= 0x036F) {
            continue; // combining mark: e + acute is the same name as e-acute
        }
        if (code >= 0xFF01 && code <= 0xFF5E) {
            code -= 0xFEE0; // full-width ASCII
        }
        if (code < 0x80) {
            key += static_cast<char>(std::tolower(static_cast<unsigned char>(code)));
            continue;
        }
        // Latin-1 and Latin Extended-A letters fold to their base letter.
        const char* base = nullptr;
        if ((code >= 0xC0 && code <= 0xC5) || (code >= 0xE0 && code <= 0xE5)
            || (code >= 0x100 && code <= 0x105)) base = "a";
        else if (code == 0xC6 || code == 0xE6) base = "ae";
        else if (code == 0xC7 || code == 0xE7 || (code >= 0x106 && code <= 0x10D)) base = "c";
        else if (code == 0xD0 || code == 0xF0 || (code >= 0x10E && code <= 0x111)) base = "d";
        else if ((code >= 0xC8 && code <= 0xCB) || (code >= 0xE8 && code <= 0xEB)
            || (code >= 0x112 && code <= 0x11B)) base = "e";
        else if (code >= 0x11C && code <= 0x123) base = "g";
        else if (code >= 0x124 && code <= 0x127) base = "h";
        else if ((code >= 0xCC && code <= 0xCF) || (code >= 0xEC && code <= 0xEF)
            || (code >= 0x128 && code <= 0x131)) base = "i";
        else if (code >= 0x134 && code <= 0x135) base = "j";
        else if (code >= 0x136 && code <= 0x137) base = "k";
        else if (code >= 0x139 && code <= 0x142) base = "l";
        else if (code == 0xD1 || code == 0xF1 || (code >= 0x143 && code <= 0x14B)) base = "n";
        else if ((code >= 0xD2 && code <= 0xD6) || (code >= 0xF2 && code <= 0xF6)
            || code == 0xD8 || code == 0xF8 || (code >= 0x14C && code <= 0x151)) base = "o";
        else if (code == 0x152 || code == 0x153) base = "oe";
        else if (code >= 0x154 && code <= 0x159) base = "r";
        else if (code >= 0x15A && code <= 0x161) base = "s";
        else if (code == 0xDF) base = "ss";
        else if (code >= 0x162 && code <= 0x167) base = "t";
        else if ((code >= 0xD9 && code <= 0xDC) || (code >= 0xF9 && code <= 0xFC)
            || (code >= 0x168 && code <= 0x173)) base = "u";
        else if (code == 0xDD || code == 0xFD || code == 0xFF
            || (code >= 0x174 && code <= 0x178)) base = "y";
        else if (code == 0xDE || code == 0xFE) base = "th";
        else if (code >= 0x179 && code <= 0x17E) base = "z";
        if (base != nullptr) {
            key += base;
        } else {
            // Anything else is kept, lower-cased where the range is a simple
            // upper/lower pair (Greek, Cyrillic), so distinct names stay
            // distinct while case variants still collide.
            if ((code >= 0x391 && code <= 0x3A1) || (code >= 0x3A3 && code <= 0x3AB)
                || (code >= 0x410 && code <= 0x42F)) {
                code += 0x20;
            }
            if (code < 0x800) {
                key += static_cast<char>(0xC0 | (code >> 6));
                key += static_cast<char>(0x80 | (code & 0x3F));
            } else {
                key += static_cast<char>(0xE0 | ((code >> 12) & 0x0F));
                key += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                key += static_cast<char>(0x80 | (code & 0x3F));
            }
        }
    }

    // A component ending in a dot or space is the same file on filesystems
    // that strip them.
    std::string result;
    size_t start = 0;
    while (true) {
        const size_t slash = key.find('/', start);
        std::string part = slash == std::string::npos
            ? key.substr(start) : key.substr(start, slash - start);
        while (part.size() > 1 && (part.back() == '.' || part.back() == ' ')) {
            part.pop_back();
        }
        if (!result.empty()) {
            result += '/';
        }
        result += part;
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return result;
}

// Pushes a folder's own entries to the disk. A rename that follows a write is
// only durable once the folder holding it is synced.
bool sync_directory(const fs::path& directory)
{
    const int fd = open(directory.string().c_str(), O_RDONLY);
    if (fd == -1) {
        return false;
    }
    const bool ok = fsync(fd) == 0;
    close(fd);
    return ok;
}

std::string random_suffix()
{
    static std::atomic<uint64_t> counter { 0 };
    uint64_t value = 0;
    const int fd = open("/dev/urandom", O_RDONLY);
    if (fd != -1) {
        unsigned char bytes[8];
        if (read(fd, bytes, sizeof(bytes)) == static_cast<ssize_t>(sizeof(bytes))) {
            std::memcpy(&value, bytes, sizeof(value));
        }
        close(fd);
    }
    if (value == 0) {
        std::random_device device;
        value = (static_cast<uint64_t>(device()) << 32) | device();
    }
    value ^= static_cast<uint64_t>(getpid()) << 32;
    value ^= counter.fetch_add(1) * 0x9E3779B97F4A7C15ull;
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(value));
    return text;
}

// Creates every folder between `root` (trusted, already there) and `target`
// inclusive, refusing to walk through a symlink or a non-folder below the
// root: an import must not write outside the tree it was given because a
// folder inside it was replaced by a link.
bool ensure_directories_under(const fs::path& root, const fs::path& target)
{
    const fs::path relative = target.lexically_relative(root);
    if (relative.empty() || relative == ".") {
        std::error_code ec;
        const fs::file_status status = fs::symlink_status(target, ec);
        return !ec && fs::is_directory(status) && !fs::is_symlink(status);
    }
    if (*relative.begin() == "..") {
        return fail("Cannot write outside " + root.string() + ".");
    }

    fs::path current = root;
    for (const fs::path& part : relative) {
        if (part == "." || part.empty()) {
            continue;
        }
        current /= part;
        std::error_code ec;
        const fs::file_status status = fs::symlink_status(current, ec);
        if (!ec) {
            if (fs::is_symlink(status) || !fs::is_directory(status)) {
                return fail("Cannot write through " + current.string()
                    + ": it is not a folder. Remove it and try again.");
            }
            continue;
        }
        ec.clear();
        if (!fs::create_directory(current, ec) && ec) {
            return fail("Cannot create " + current.string() + ": " + ec.message());
        }
    }
    return true;
}

// Opens a file for writing without following a symlink at the final path and
// without blocking on a FIFO or writing to a device: a link is removed, any
// other non-regular file is refused.
FILE* open_output_no_follow(const fs::path& destination)
{
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(destination, ec);
    if (!ec) {
        if (fs::is_symlink(status)) {
            fs::remove(destination, ec);
            if (ec) {
                return nullptr;
            }
        } else if (!fs::is_regular_file(status)) {
            errno = EINVAL;
            return nullptr;
        }
    }
    const int fd = open(destination.string().c_str(),
        O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
    if (fd == -1) {
        return nullptr;
    }
    FILE* file = fdopen(fd, "wb");
    if (file == nullptr) {
        close(fd);
    }
    return file;
}

// Flushes, syncs and closes, reporting a failure at any step: a full disk
// often only says so here.
bool finish_output(FILE* file)
{
    bool ok = std::fflush(file) == 0;
    if (ok && fsync(fileno(file)) != 0) {
        ok = false;
    }
    if (std::fclose(file) != 0) {
        ok = false;
    }
    return ok;
}

// Refuses early, before anything is written, when the volume plainly cannot
// hold what an import is about to unpack. Unknown free space (a filesystem
// that will not say) does not block the import.
bool require_free_space(const fs::path& near, uint64_t needed)
{
    fs::path probe = near;
    std::error_code ec;
    while (!probe.empty() && !fs::exists(probe, ec)) {
        ec.clear();
        if (probe == probe.parent_path()) {
            break;
        }
        probe = probe.parent_path();
    }
    ec.clear();
    const fs::space_info space = fs::space(probe, ec);
    if (ec) {
        return true;
    }
    const uint64_t margin = std::min<uint64_t>(64ull * 1024 * 1024,
        needed / 4 + 1024 * 1024);
    if (needed > space.available || space.available - needed < margin) {
        return fail("There is not enough free storage for this import. "
            "Free some space and try again.");
    }
    return true;
}

// Whether a top-level name is one of the launcher's own journal or token
// names, which an archive must never be allowed to plant: recovery trusts a
// journal folder beside an installation, so a crafted archive that could
// create one for the other game could have that game's data deleted.
bool is_journal_name(const std::string& name)
{
    const std::string lower = lower_ascii(name);
    if (lower.rfind(".vaultos-", 0) == 0 || lower.rfind(".vaultos.", 0) == 0) {
        return true;
    }
    const std::string suffix = ".vaultos-install";
    if (lower.size() >= suffix.size()
        && lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) == 0) {
        return true;
    }
    const std::string token = ".vaultos-install.token";
    return lower.size() >= token.size()
        && lower.compare(lower.size() - token.size(), token.size(), token) == 0;
}

// Names the launcher never replaces or journals, whichever game is installed.
bool is_reserved_name(const std::string& name)
{
    const std::string lower = lower_ascii(name);
    return lower == "vaultos" || lower == "backups" || lower == "savegame"
        || lower == "fallout1" || lower == "fallout2" || is_journal_name(name);
}

// ---------------------------------------------------------------------------
// ZIP reader
// ---------------------------------------------------------------------------

struct ZipEntry {
    std::string name;     // sanitized, forward slashes
    std::string raw_name; // as the central directory spells it, for the local check
    uint16_t method = 0;
    uint16_t flags = 0;
    uint64_t archive_size = 0;
    uint32_t crc = 0;
    uint64_t compressed_size = 0;
    uint64_t uncompressed_size = 0;
    uint64_t local_header_offset = 0;
};

// One file a source can hand over, whichever container it came from.
struct SourceFile {
    std::string name;
    uint64_t size = 0;
    const ZipEntry* zip = nullptr; // set for a ZIP, which reads it in place
    size_t disc = 0;               // index into a disc image's file list
};

uint16_t read_u16(const unsigned char* data)
{
    return static_cast<uint16_t>(data[0] | (data[1] << 8));
}

uint32_t read_u32(const unsigned char* data)
{
    return static_cast<uint32_t>(data[0])
        | (static_cast<uint32_t>(data[1]) << 8)
        | (static_cast<uint32_t>(data[2]) << 16)
        | (static_cast<uint32_t>(data[3]) << 24);
}

bool read_at(std::ifstream& stream, uint64_t offset, void* data, size_t size)
{
    stream.clear();
    stream.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!stream) {
        return false;
    }
    stream.read(static_cast<char*>(data), static_cast<std::streamsize>(size));
    return stream.gcount() == static_cast<std::streamsize>(size);
}

bool is_junk_entry(const std::string& name)
{
    std::string lower = lower_ascii(name);
    size_t slash = lower.find_last_of('/');
    std::string base = slash == std::string::npos ? lower : lower.substr(slash + 1);

    if (base == ".ds_store" || base == "thumbs.db" || base == "desktop.ini") {
        return true;
    }
    if (base.size() >= 2 && base[0] == '.' && base[1] == '_') {
        return true; // AppleDouble metadata
    }
    if (lower == "__macosx" || lower.rfind("__macosx/", 0) == 0
        || lower.find("/__macosx/") != std::string::npos) {
        return true;
    }
    return false;
}

// Normalizes an archive path and rejects absolute paths and traversal.
bool sanitize_entry_name(const std::string& name, std::string& result)
{
    if (name.size() > 1024) {
        return false;
    }
    for (unsigned char character : name) {
        // A control character (NUL above all) would truncate the path at the
        // first C-string API it met, writing a different file than the
        // directory describes.
        if (character < 0x20 || character == 0x7F) {
            return false;
        }
    }

    std::string path = name;
    std::replace(path.begin(), path.end(), '\\', '/');

    if (path.empty() || path[0] == '/') {
        return false;
    }
    if (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':') {
        return false;
    }

    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= path.size()) {
        size_t slash = path.find('/', start);
        std::string part = slash == std::string::npos
            ? path.substr(start)
            : path.substr(start, slash - start);

        if (!part.empty() && part != ".") {
            if (part == ".." || part.size() > 255
                || part.find(':') != std::string::npos
                || part.back() == '.' || part.back() == ' ') {
                return false;
            }
            parts.push_back(part);
        }

        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }

    if (parts.empty()) {
        return false;
    }

    result.clear();
    for (size_t index = 0; index < parts.size(); index++) {
        if (index != 0) {
            result += '/';
        }
        result += parts[index];
    }

    return true;
}

// The most a ZIP is allowed to hold and produce. The sizes it declares are
// checked against this before anything is unpacked, and again while the data is
// written, so a crafted archive cannot fill the device.
const uint64_t kMaxArchiveBytes = 4ull * 1024ull * 1024ull * 1024ull;
const size_t kMaxArchiveEntries = 50000;

bool load_archive(const char* path, std::ifstream& archive, std::vector<ZipEntry>& entries)
{
    archive.open(path, std::ios::binary);
    if (!archive) {
        return fail("Cannot open the game archive. Make sure the file is still available.");
    }

    archive.seekg(0, std::ios::end);
    std::streamoff end = archive.tellg();
    if (end < 22) {
        return fail("This file is not a valid archive.");
    }
    uint64_t file_size = static_cast<uint64_t>(end);

    // End of central directory record lives in the last 64 KB (maximum comment).
    uint64_t tail_size = std::min<uint64_t>(file_size, 65557);
    std::vector<unsigned char> tail(static_cast<size_t>(tail_size));
    if (!read_at(archive, file_size - tail_size, tail.data(), tail.size())) {
        return fail("Cannot read the archive.");
    }

    bool found = false;
    size_t eocd = 0;
    for (size_t index = tail.size() - 22 + 1; index-- > 0;) {
        if (read_u32(&tail[index]) != 0x06054b50) {
            continue;
        }
        uint16_t comment_length = read_u16(&tail[index + 20]);
        // The record and its comment must end exactly at the end of the
        // file: a signature inside a comment or trailing data is not the
        // directory, however plausible its fields look.
        if (index + 22 + comment_length != tail.size()) {
            continue;
        }
        eocd = index;
        found = true;
        break;
    }

    if (!found) {
        return fail("This file is not a valid archive.");
    }

    const uint16_t disk_number = read_u16(&tail[eocd + 4]);
    const uint16_t directory_disk = read_u16(&tail[eocd + 6]);
    const uint16_t entries_on_disk = read_u16(&tail[eocd + 8]);
    uint16_t entry_count = read_u16(&tail[eocd + 10]);
    uint32_t directory_size = read_u32(&tail[eocd + 12]);
    uint32_t directory_offset = read_u32(&tail[eocd + 16]);

    if (disk_number != 0 || directory_disk != 0 || entries_on_disk != entry_count) {
        return fail("Multi-disk ZIP archives are not supported.");
    }
    if (entry_count > kMaxArchiveEntries) {
        return fail("This ZIP archive holds too many files.");
    }

    if (entry_count == 0xffff || directory_size == 0xffffffff || directory_offset == 0xffffffff) {
        return fail("ZIP64 archives are not supported. Re-create the ZIP without ZIP64.");
    }

    if (entry_count == 0) {
        return fail("The ZIP archive is empty.");
    }

    const uint64_t eocd_offset = file_size - tail_size + eocd;
    if (static_cast<uint64_t>(directory_offset) + directory_size != eocd_offset) {
        return fail("This ZIP archive is damaged (bad central directory).");
    }
    if (directory_size > 64 * 1024 * 1024) {
        return fail("This ZIP archive is too large to index.");
    }

    std::vector<unsigned char> directory(directory_size);
    if (!read_at(archive, directory_offset, directory.data(), directory.size())) {
        return fail("Cannot read the ZIP archive directory.");
    }

    uint64_t total_uncompressed = 0;
    uint64_t total_compressed = 0;
    std::unordered_map<std::string, std::string> seen_names;
    entries.reserve(entry_count);

    size_t cursor = 0;
    for (uint16_t index = 0; index < entry_count; index++) {
        if (cursor + 46 > directory.size()) {
            return fail("This ZIP archive is damaged (truncated directory).");
        }
        if (read_u32(&directory[cursor]) != 0x02014b50) {
            return fail("This ZIP archive is damaged (bad directory entry).");
        }

        uint16_t flags = read_u16(&directory[cursor + 8]);
        uint16_t method = read_u16(&directory[cursor + 10]);
        uint32_t crc = read_u32(&directory[cursor + 16]);
        uint32_t compressed_size = read_u32(&directory[cursor + 20]);
        uint32_t uncompressed_size = read_u32(&directory[cursor + 24]);
        uint16_t name_length = read_u16(&directory[cursor + 28]);
        uint16_t extra_length = read_u16(&directory[cursor + 30]);
        uint16_t comment_length = read_u16(&directory[cursor + 32]);
        const uint16_t disk_start = read_u16(&directory[cursor + 34]);
        const uint32_t external_attributes = read_u32(&directory[cursor + 38]);
        uint32_t local_offset = read_u32(&directory[cursor + 42]);

        if (cursor + 46 + name_length + extra_length + comment_length > directory.size()) {
            return fail("This ZIP archive is damaged (truncated directory entry).");
        }

        std::string raw_name(
            reinterpret_cast<const char*>(&directory[cursor + 46]),
            name_length);

        cursor += 46 + name_length + extra_length + comment_length;

        if (flags & 0x0001) {
            return fail("Password protected ZIP archives are not supported.");
        }
        // Only the data-descriptor and UTF-8 flags are understood; anything
        // else (strong encryption, patched data, masked headers) changes how
        // the entry must be read, so it is refused rather than guessed at.
        if (flags & ~static_cast<uint16_t>(0x080E)) {
            return fail("This ZIP archive uses a feature that is not supported.");
        }
        if (disk_start != 0) {
            return fail("Multi-disk ZIP archives are not supported.");
        }
        // A Unix symlink (or device, FIFO, socket) entry is never recreated
        // as one, and its link target is not game data either.
        const uint32_t unix_type = (external_attributes >> 16) & 0170000;
        if (unix_type != 0 && unix_type != 0100000 && unix_type != 0040000) {
            return fail("This ZIP archive holds a link or special file, which is not supported.");
        }

        bool is_directory = !raw_name.empty() && (raw_name.back() == '/' || raw_name.back() == '\\');
        std::string name;
        if (!sanitize_entry_name(raw_name, name)) {
            continue; // unsafe path, ignore it
        }

        if (is_junk_entry(name)) {
            continue;
        }

        {
            // Two entries one filesystem would store as one file must not
            // silently overwrite each other in extraction order.
            const std::string key = collision_key(name);
            const auto seen = seen_names.find(key);
            if (seen != seen_names.end()) {
                return fail("This ZIP archive holds two files with the same name ("
                    + quote(seen->second) + " and " + quote(name) + ").");
            }
            seen_names.emplace(key, name);
        }

        if (method != 0 && method != 8) {
            return fail("The ZIP uses an unsupported compression method (only stored and deflate are supported).");
        }

        if (compressed_size == 0xffffffff || uncompressed_size == 0xffffffff || local_offset == 0xffffffff) {
            return fail("ZIP64 archives are not supported. Re-create the ZIP without ZIP64.");
        }

        if (is_directory) {
            continue;
        }

        ZipEntry entry;
        entry.name = std::move(name);
        entry.raw_name = raw_name;
        entry.method = method;
        entry.flags = flags;
        entry.archive_size = file_size;
        entry.crc = crc;
        entry.compressed_size = compressed_size;
        entry.uncompressed_size = uncompressed_size;
        entry.local_header_offset = local_offset;
        entries.push_back(std::move(entry));

        total_uncompressed += uncompressed_size;
        total_compressed += compressed_size;
        if (total_uncompressed > kMaxArchiveBytes || total_compressed > kMaxArchiveBytes) {
            return fail("This ZIP archive holds too much data to unpack.");
        }
        if (static_cast<uint64_t>(local_offset) >= directory_offset) {
            return fail("This ZIP archive is damaged (entry outside the archive body).");
        }
    }

    if (cursor != directory.size()) {
        return fail("This ZIP archive is damaged (directory size mismatch).");
    }

    if (entries.empty()) {
        return fail("The archive contains no usable files.");
    }

    return true;
}

// The prefixes (lower-cased) under which a `data` folder with a real file in
// it sits, computed in one pass: the prefix search used to lower-case every
// entry for every candidate, which a crafted archive with tens of thousands
// of master.dat names turned into quadratic work.
std::unordered_set<std::string> data_prefixes(const std::vector<SourceFile>& entries)
{
    std::unordered_set<std::string> prefixes;
    for (const SourceFile& entry : entries) {
        const std::string lower = lower_ascii(entry.name);
        size_t position = lower.find("/data/");
        while (position != std::string::npos) {
            // Only a data folder that holds something other than saves is
            // game data; an archive of saves alone is not an installation.
            const std::string rest = lower.substr(position + 6);
            if (!rest.empty() && rest.rfind("savegame/", 0) != 0
                && rest != "savegame" && rest.rfind("savegame.", 0) != 0) {
                prefixes.insert(lower.substr(0, position + 1));
                break;
            }
            position = lower.find("/data/", position + 1);
        }
        if (lower.rfind("data/", 0) == 0) {
            const std::string rest = lower.substr(5);
            if (!rest.empty() && rest.rfind("savegame/", 0) != 0
                && rest != "savegame" && rest.rfind("savegame.", 0) != 0) {
                prefixes.insert(std::string());
            }
        }
    }
    return prefixes;
}

bool has_data_folder(const std::vector<SourceFile>& entries, const std::string& prefix)
{
    return data_prefixes(entries).count(lower_ascii(prefix)) != 0;
}

// Locates the folder containing the game: archives either store it at the root or
// inside a single wrapper folder, and preferring one that also holds `data` keeps
// an unrelated stray master.dat from winning.
std::string find_game_prefix(const std::vector<SourceFile>& entries)
{
    struct Candidate {
        std::string prefix;
        int depth;
        int priority;
    };

    const std::unordered_set<std::string> with_data = data_prefixes(entries);
    std::vector<Candidate> candidates;
    std::unordered_set<std::string> seen;

    for (const SourceFile& entry : entries) {
        size_t slash = entry.name.find_last_of('/');
        std::string base = lower_ascii(slash == std::string::npos ? entry.name : entry.name.substr(slash + 1));

        int priority;
        if (base == "master.dat") {
            priority = 0;
        } else if (base == "critter.dat") {
            priority = 1;
        } else {
            continue;
        }

        std::string directory = slash == std::string::npos ? "" : entry.name.substr(0, slash + 1);
        if (!seen.insert(lower_ascii(directory) + "#" + std::to_string(priority)).second) {
            continue;
        }
        int depth = static_cast<int>(std::count(directory.begin(), directory.end(), '/'));
        candidates.push_back({ directory, depth, priority });
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
        if (left.depth != right.depth) {
            return left.depth < right.depth;
        }
        return left.priority < right.priority;
    });

    for (const Candidate& candidate : candidates) {
        if (with_data.count(lower_ascii(candidate.prefix)) != 0) {
            return candidate.prefix;
        }
    }

    return candidates.empty() ? "" : candidates.front().prefix;
}

bool write_streamed(FILE* output, const unsigned char* data, size_t size, uLong& crc, uint64_t& written)
{
    if (size != 0 && std::fwrite(data, 1, size, output) != size) {
        return false;
    }
    crc = crc32(crc, data, static_cast<uInt>(size));
    written += size;
    g_progress_done.fetch_add(size);
    return true;
}

// Extracts one entry under `root` (the tree the caller owns; the destination
// must lie inside it), never following a symlinked folder below the root or a
// symlink at the final path.
bool extract_entry(std::ifstream& archive, const ZipEntry& entry, const fs::path& destination,
    const fs::path& root = fs::path())
{
    unsigned char header[30];
    if (!read_at(archive, entry.local_header_offset, header, sizeof(header))) {
        return fail("Cannot read " + quote(entry.name) + " from the archive.");
    }
    if (read_u32(header) != 0x04034b50) {
        return fail("The ZIP entry " + quote(entry.name) + " is damaged.");
    }

    // The local header must describe the same entry as the central directory:
    // a parser that trusted only one of them could be made to read data the
    // directory never described.
    const uint16_t local_flags = read_u16(header + 6);
    const uint16_t local_method = read_u16(header + 8);
    const uint32_t local_crc = read_u32(header + 14);
    const uint32_t local_compressed = read_u32(header + 18);
    const uint32_t local_uncompressed = read_u32(header + 22);
    uint16_t name_length = read_u16(header + 26);
    uint16_t extra_length = read_u16(header + 28);

    if (local_method != entry.method || local_flags != entry.flags) {
        return fail("The ZIP entry " + quote(entry.name) + " is damaged (header mismatch).");
    }
    // With a data descriptor the local sizes and CRC are written after the
    // data and may be zero here; without one they must agree exactly.
    if ((entry.flags & 0x0008) == 0
        && (local_crc != entry.crc
            || local_compressed != entry.compressed_size
            || local_uncompressed != entry.uncompressed_size)) {
        return fail("The ZIP entry " + quote(entry.name) + " is damaged (header mismatch).");
    }

    std::string local_name(name_length, '\0');
    if (name_length != 0
        && !read_at(archive, entry.local_header_offset + 30, &local_name[0], name_length)) {
        return fail("Cannot read " + quote(entry.name) + " from the archive.");
    }
    if (local_name != entry.raw_name) {
        return fail("The ZIP entry " + quote(entry.name) + " is damaged (header mismatch).");
    }

    const uint64_t data_offset = entry.local_header_offset + 30 + name_length + extra_length;
    if (data_offset > entry.archive_size
        || entry.compressed_size > entry.archive_size - data_offset) {
        return fail("The ZIP entry " + quote(entry.name) + " is truncated.");
    }

    archive.clear();
    archive.seekg(static_cast<std::streamoff>(data_offset), std::ios::beg);
    if (!archive) {
        return fail("Cannot read " + quote(entry.name) + " from the archive.");
    }

    // The declared size is the bound while the entry is written, not a value to
    // compare against afterwards: a crafted entry cannot produce more than it
    // says it does, however its stream is laid out.
    const uint64_t limit = entry.uncompressed_size;

    if (!root.empty()) {
        if (!ensure_directories_under(root, destination.parent_path())) {
            return false;
        }
    } else {
        std::error_code ec;
        fs::create_directories(destination.parent_path(), ec);
        if (ec) {
            return fail("Cannot create " + destination.parent_path().string() + ": " + ec.message());
        }
    }

    FILE* output = open_output_no_follow(destination);
    if (output == nullptr) {
        return fail("Cannot write " + destination.string() + ". The device may be out of storage.");
    }

    uLong crc = crc32(0L, Z_NULL, 0);
    uint64_t written = 0;
    bool ok = true;

    const size_t buffer_size = 64 * 1024;
    std::vector<unsigned char> input(buffer_size);
    std::vector<unsigned char> output_buffer(buffer_size);

    if (entry.method == 0) {
        if (entry.compressed_size != entry.uncompressed_size) {
            ok = fail("The ZIP entry " + quote(entry.name) + " is damaged.");
        }
        uint64_t remaining = entry.compressed_size;
        while (ok && remaining > 0) {
            size_t chunk = static_cast<size_t>(std::min<uint64_t>(remaining, buffer_size));
            if (static_cast<uint64_t>(chunk) > limit - written) {
                ok = fail("The ZIP entry " + quote(entry.name) + " unpacks to more than it says it does.");
                break;
            }
            archive.read(reinterpret_cast<char*>(input.data()), static_cast<std::streamsize>(chunk));
            if (archive.gcount() != static_cast<std::streamsize>(chunk)) {
                ok = fail("The ZIP entry " + quote(entry.name) + " is truncated.");
                break;
            }
            if (!write_streamed(output, input.data(), chunk, crc, written)) {
                ok = fail("Cannot write " + destination.string() + ". The device may be out of storage.");
                break;
            }
            remaining -= chunk;
        }
    } else {
        z_stream stream;
        std::memset(&stream, 0, sizeof(stream));

        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
            std::fclose(output);
            std::error_code remove_ec;
            fs::remove(destination, remove_ec);
            return fail("Cannot initialize the decompressor.");
        }

        uint64_t remaining = entry.compressed_size;
        bool finished = false;

        while (ok && !finished) {
            if (stream.avail_in == 0 && remaining > 0) {
                size_t chunk = static_cast<size_t>(std::min<uint64_t>(remaining, buffer_size));
                archive.read(reinterpret_cast<char*>(input.data()), static_cast<std::streamsize>(chunk));
                if (archive.gcount() != static_cast<std::streamsize>(chunk)) {
                    ok = fail("The ZIP entry " + quote(entry.name) + " is truncated.");
                    break;
                }
                remaining -= chunk;
                stream.next_in = input.data();
                stream.avail_in = static_cast<uInt>(chunk);
            }

            stream.next_out = output_buffer.data();
            stream.avail_out = static_cast<uInt>(output_buffer.size());

            int result = inflate(&stream, Z_NO_FLUSH);
            if (result != Z_OK && result != Z_STREAM_END) {
                ok = fail("Cannot decompress " + quote(entry.name) + " (damaged ZIP).");
                break;
            }

            size_t produced = output_buffer.size() - stream.avail_out;
            if (static_cast<uint64_t>(produced) > limit - written) {
                ok = fail("The ZIP entry " + quote(entry.name) + " unpacks to more than it says it does.");
                break;
            }
            if (produced > 0 && !write_streamed(output, output_buffer.data(), produced, crc, written)) {
                ok = fail("Cannot write " + destination.string() + ". The device may be out of storage.");
                break;
            }

            if (result == Z_STREAM_END) {
                finished = true;
            } else if (produced == 0 && stream.avail_in == 0 && remaining == 0) {
                ok = fail("The ZIP entry " + quote(entry.name) + " is damaged.");
                break;
            }
        }

        inflateEnd(&stream);
    }

    // A flush or close failure is a truncated file, however well the writes
    // went; it is reported and the partial file removed, never committed.
    if (!finish_output(output) && ok) {
        ok = fail("Cannot write " + destination.string() + ". The device may be out of storage.");
    }

    if (!ok) {
        std::error_code remove_ec;
        fs::remove(destination, remove_ec);
        return false;
    }

    if (written != entry.uncompressed_size) {
        std::error_code remove_ec;
        fs::remove(destination, remove_ec);
        return fail("The ZIP entry " + quote(entry.name) + " has an unexpected size.");
    }

    if (static_cast<uint32_t>(crc) != entry.crc) {
        std::error_code remove_ec;
        fs::remove(destination, remove_ec);
        return fail("The ZIP entry " + quote(entry.name) + " failed its integrity check.");
    }

    return true;
}

// ---------------------------------------------------------------------------
// Installed game layout
// ---------------------------------------------------------------------------

struct InstallLayout {
    std::string master_dat;
    std::string critter_dat;
    std::string patch000_dat;
    std::string ce_dat;
    std::string data_folder;
    std::string music_path;
};

bool is_fallout2(int32_t game)
{
    return game == LAUNCHER_GAME_FALLOUT2;
}

bool is_fallout2(const LauncherOptions& options)
{
    return is_fallout2(options.game);
}

const char* game_name(const LauncherOptions& options)
{
    return is_fallout2(options) ? "Fallout 2" : "Fallout";
}

// Every spelling of `wanted` in a folder, exact spelling first and the rest
// in a fixed order, so a case-sensitive volume holding both `Data` and
// `data` resolves the same way on every launch rather than by directory
// iteration order.
std::vector<std::string> find_children(const fs::path& directory, const std::string& wanted,
    bool want_directory)
{
    std::vector<std::string> matches;
    std::error_code ec;
    fs::directory_iterator iterator(directory, ec);
    const fs::directory_iterator last;
    const std::string wanted_lower = lower_ascii(wanted);

    while (!ec && iterator != last) {
        const fs::path path = iterator->path();
        const std::string name = path.filename().string();
        std::error_code type_ec;
        const bool is_directory = iterator->is_directory(type_ec);
        iterator.increment(ec);
        if (type_ec || lower_ascii(name) != wanted_lower || want_directory != is_directory) {
            continue;
        }
        matches.push_back(name);
    }

    std::sort(matches.begin(), matches.end(), [&wanted](const std::string& left,
        const std::string& right) {
        if ((left == wanted) != (right == wanted)) {
            return left == wanted;
        }
        return left < right;
    });
    return matches;
}

std::string find_child(const fs::path& directory, const std::string& wanted, bool want_directory)
{
    const std::vector<std::string> matches = find_children(directory, wanted, want_directory);
    return matches.empty() ? std::string() : matches.front();
}

InstallLayout detect_layout(const fs::path& install_dir)
{
    InstallLayout layout;
    layout.master_dat = find_child(install_dir, "master.dat", false);
    layout.critter_dat = find_child(install_dir, "critter.dat", false);
    layout.patch000_dat = find_child(install_dir, "patch000.dat", false);
    layout.ce_dat = find_child(install_dir, "ce.dat", false);
    {
        const std::vector<std::string> data_folders = find_children(install_dir, "data", true);
        layout.data_folder = data_folders.empty() ? std::string() : data_folders.front();
        if (data_folders.size() > 1) {
            // Two spellings on a case-sensitive volume: the one holding the
            // player's saves (or the sound tree) is the live one.
            for (const std::string& candidate : data_folders) {
                if (!find_child(install_dir / candidate, "savegame", true).empty()
                    || !find_child(install_dir / candidate, "sound", true).empty()) {
                    layout.data_folder = candidate;
                    break;
                }
            }
        }
    }

    if (!layout.data_folder.empty()) {
        std::string sound = find_child(install_dir / layout.data_folder, "sound", true);
        if (!sound.empty()) {
            std::string music = find_child(install_dir / layout.data_folder / sound, "music", true);
            if (!music.empty()) {
                layout.music_path = layout.data_folder + "/" + sound + "/" + music + "/";
            }
        }
    }

    if (layout.music_path.empty()) {
        std::string sound = find_child(install_dir, "sound", true);
        if (!sound.empty()) {
            std::string music = find_child(install_dir / sound, "music", true);
            if (!music.empty()) {
                layout.music_path = sound + "/" + music + "/";
            }
        }
    }

    if (layout.music_path.empty()) {
        layout.music_path = "sound/music/";
    }

    return layout;
}

fs::path savegame_root(const fs::path& install_dir)
{
    InstallLayout layout = detect_layout(install_dir);
    if (!layout.data_folder.empty()) {
        return install_dir / layout.data_folder / "SAVEGAME";
    }

    return install_dir / "SAVEGAME";
}

bool folder_has_saves(const fs::path& root)
{
    std::error_code ec;
    fs::directory_iterator iterator(root, ec);
    if (ec) {
        return false;
    }

    const fs::directory_iterator last;
    while (!ec && iterator != last) {
        const fs::path path = iterator->path();
        std::error_code type_ec;
        const bool is_directory = iterator->is_directory(type_ec);
        iterator.increment(ec);
        if (type_ec || !is_directory) {
            continue;
        }
        if (!find_child(path, "save.dat", false).empty()) {
            return true;
        }
    }

    return false;
}

// A save the engine can read: the signature both engines write, and at least
// the header, preview and map name that precede the game state. Anything
// shorter or unsigned is not a save, however it is named.
bool is_plausible_save_file(const fs::path& path)
{
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    if (ec || fs::is_symlink(status) || !fs::is_regular_file(status)) {
        return false;
    }
    const uint64_t size = fs::file_size(path, ec);
    // 131 bytes of header, a 224x133 preview, 128 bytes of map name.
    if (ec || size < 131 + 224 * 133 + 128) {
        return false;
    }
    std::ifstream stream(path, std::ios::binary);
    char signature[18] = { 0 };
    stream.read(signature, sizeof(signature));
    return stream.gcount() == static_cast<std::streamsize>(sizeof(signature))
        && std::memcmp(signature, "FALLOUT SAVE FILE", 17) == 0;
}

bool folder_has_plausible_save(const fs::path& root)
{
    std::error_code ec;
    fs::directory_iterator iterator(root, ec);
    const fs::directory_iterator last;
    while (!ec && iterator != last) {
        const fs::path path = iterator->path();
        iterator.increment(ec);
        const std::string save = find_child(path, "save.dat", false);
        if (!save.empty() && is_plausible_save_file(path / save)) {
            return true;
        }
    }
    return false;
}

// Both engines write saves to SAVEGAME/SLOTnn under the patches directory, the
// game's own data folder. The original installation ships it, minimal archives
// often do not, so make sure it exists.
bool ensure_save_directories(const fs::path& install_dir)
{
    std::error_code ec;
    const fs::path root = savegame_root(install_dir);

    // The folder above the saves must be a real folder: a symlink there
    // would put the slots wherever it points.
    const fs::path parent = root.parent_path();
    if (!parent.empty()) {
        const fs::file_status parent_status = fs::symlink_status(parent, ec);
        if (!ec && (fs::is_symlink(parent_status) || !fs::is_directory(parent_status))) {
            return fail("Cannot use " + parent.string() + ": it is not a folder.");
        }
        ec.clear();
    }

    // An import the system stopped half way leaves the saves it replaced beside
    // the folder: put them back before an empty folder takes their place. The
    // previous folder is only ever renamed back, never deleted here.
    const fs::path previous = parent / (root.filename().string() + ".previous");
    ec.clear();
    const fs::file_status root_status = fs::symlink_status(root, ec);
    const bool has_root = !ec;
    ec.clear();
    const fs::file_status previous_status = fs::symlink_status(previous, ec);
    const bool has_previous = !ec && fs::is_directory(previous_status)
        && !fs::is_symlink(previous_status);
    ec.clear();

    if (has_root && (fs::is_symlink(root_status) || !fs::is_directory(root_status))) {
        // A file (or link) where the save folder belongs: creating slots
        // under it would fail silently and the merge would let it win over
        // the player's saves, so this is fatal to whatever asked.
        return fail("Cannot use " + root.string()
            + ": a file is where the save folder belongs. Remove it and try again.");
    }
    if (!has_root && has_previous) {
        fs::rename(previous, root, ec);
        if (ec) {
            return fail("Cannot restore " + previous.string() + ": " + ec.message());
        }
        sync_directory(parent);
    }

    for (int slot = 1; slot <= 10; slot++) {
        char name[16];
        std::snprintf(name, sizeof(name), "SLOT%02d", slot);
        const fs::path slot_path = root / name;
        ec.clear();
        const fs::file_status slot_status = fs::symlink_status(slot_path, ec);
        if (!ec) {
            if (fs::is_symlink(slot_status) || !fs::is_directory(slot_status)) {
                return fail("Cannot use " + slot_path.string()
                    + ": a file is where a save slot belongs. Remove it and try again.");
            }
            continue;
        }
        ec.clear();
        fs::create_directories(slot_path, ec);
        if (ec) {
            return fail("Cannot create " + slot_path.string() + ": " + ec.message());
        }
    }
    return true;
}

bool has_save_files(const fs::path& install_dir)
{
    return folder_has_saves(savegame_root(install_dir));
}

// Fallout 1 needs master.dat, critter.dat and the data folder. Fallout 2 also
// needs patch000.dat: upstream's installation notes list it as required data, and
// the engine loads it as its patch archive.
bool layout_is_complete(const InstallLayout& layout, int32_t game)
{
    return !layout.master_dat.empty()
        && !layout.critter_dat.empty()
        && !layout.data_folder.empty()
        && (!is_fallout2(game) || !layout.patch000_dat.empty());
}

uint32_t read_be32(const unsigned char* data)
{
    return (static_cast<uint32_t>(data[0]) << 24)
        | (static_cast<uint32_t>(data[1]) << 16)
        | (static_cast<uint32_t>(data[2]) << 8)
        | static_cast<uint32_t>(data[3]);
}

bool read_file_at(std::ifstream& stream, uint64_t offset, unsigned char* data, size_t size)
{
    stream.clear();
    stream.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!stream) {
        return false;
    }
    stream.read(reinterpret_cast<char*>(data), static_cast<std::streamsize>(size));
    return stream.gcount() == static_cast<std::streamsize>(size);
}

// Fallout 2 DAT: the directory tree sits at the end, described by an 8-byte
// footer. The tree must parse exactly and every entry must point inside the
// data block.
bool is_plausible_dat2(std::ifstream& stream, uint64_t size)
{
    if (size < 12) {
        return false;
    }
    unsigned char footer[8];
    if (!read_file_at(stream, size - 8, footer, sizeof(footer))) {
        return false;
    }
    const uint32_t tree_size = read_u32(footer);
    const uint32_t total_size = read_u32(footer + 4);
    if (total_size != size || tree_size < 4 || tree_size > size - 8) {
        return false;
    }
    const uint64_t tree_start = size - 8 - tree_size;
    if (tree_size > 64ull * 1024 * 1024) {
        return false;
    }
    std::vector<unsigned char> tree(static_cast<size_t>(tree_size));
    if (!read_file_at(stream, tree_start, tree.data(), tree.size())) {
        return false;
    }
    const uint32_t count = read_u32(tree.data());
    if (count == 0 || count > 1000000) {
        return false;
    }
    size_t cursor = 4;
    for (uint32_t index = 0; index < count; index++) {
        if (cursor + 4 > tree.size()) {
            return false;
        }
        const uint32_t name_length = read_u32(&tree[cursor]);
        cursor += 4;
        if (name_length == 0 || name_length > 1024 || cursor + name_length + 13 > tree.size()) {
            return false;
        }
        for (uint32_t at = 0; at < name_length; at++) {
            const unsigned char character = tree[cursor + at];
            if (character < 0x20 || character == 0x7F) {
                return false;
            }
        }
        cursor += name_length;
        const unsigned char compressed = tree[cursor];
        const uint32_t real_size = read_u32(&tree[cursor + 1]);
        const uint32_t packed_size = read_u32(&tree[cursor + 5]);
        const uint32_t offset = read_u32(&tree[cursor + 9]);
        cursor += 13;
        if (compressed > 1) {
            return false;
        }
        const uint64_t stored = compressed != 0 ? packed_size : real_size;
        if (offset > tree_start || stored > tree_start - offset) {
            return false;
        }
    }
    return cursor == tree.size();
}

// Fallout 1 DAT: a big-endian directory tree at the start. Directory names,
// then one content block per directory; the tree must parse within the file
// and every entry must point inside it.
bool is_plausible_dat1(std::ifstream& stream, uint64_t size)
{
    if (size < 16) {
        return false;
    }
    // The tree is at most a few megabytes in a real archive; reading a
    // bounded prefix keeps a crafted header from making us read the file.
    const uint64_t prefix_size = std::min<uint64_t>(size, 16ull * 1024 * 1024);
    std::vector<unsigned char> data(static_cast<size_t>(prefix_size));
    if (!read_file_at(stream, 0, data.data(), data.size())) {
        return false;
    }
    const uint32_t directories = read_be32(data.data());
    const uint32_t hint = read_be32(data.data() + 4);
    if (directories == 0 || directories > 10000 || hint == 0 || hint > 1000000) {
        return false;
    }
    size_t cursor = 16;
    for (uint32_t index = 0; index < directories; index++) {
        if (cursor >= data.size()) {
            return false;
        }
        const size_t name_length = data[cursor++];
        if (name_length == 0 || cursor + name_length > data.size()) {
            return false;
        }
        for (size_t at = 0; at < name_length; at++) {
            const unsigned char character = data[cursor + at];
            if (character < 0x20 || character == 0x7F) {
                return false;
            }
        }
        cursor += name_length;
    }
    uint64_t files = 0;
    for (uint32_t index = 0; index < directories; index++) {
        if (cursor + 16 > data.size()) {
            return false;
        }
        const uint32_t count = read_be32(&data[cursor]);
        const uint32_t fixed = read_be32(&data[cursor + 8]);
        cursor += 16;
        if (count > 1000000 || fixed != 16) {
            return false;
        }
        files += count;
        if (files > 1000000) {
            return false;
        }
        for (uint32_t file = 0; file < count; file++) {
            if (cursor >= data.size()) {
                return false;
            }
            const size_t name_length = data[cursor++];
            if (name_length == 0 || cursor + name_length + 16 > data.size()) {
                return false;
            }
            for (size_t at = 0; at < name_length; at++) {
                const unsigned char character = data[cursor + at];
                if (character < 0x20 || character == 0x7F) {
                    return false;
                }
            }
            cursor += name_length;
            const uint32_t attributes = read_be32(&data[cursor]);
            const uint32_t offset = read_be32(&data[cursor + 4]);
            const uint32_t real_size = read_be32(&data[cursor + 8]);
            const uint32_t packed_size = read_be32(&data[cursor + 12]);
            cursor += 16;
            const uint32_t mode = attributes == 0 ? 0x10 : (attributes & 0xF0);
            if (mode != 0x10 && mode != 0x20 && mode != 0x40) {
                return false;
            }
            const uint64_t stored = mode == 0x20 ? real_size
                : (packed_size != 0 ? packed_size : real_size);
            if (offset > size || stored > size - offset) {
                return false;
            }
        }
    }
    return files > 0 && cursor <= size;
}

// A DAT archive whose structure holds together, in either game's format. An
// empty or truncated file with the right name must not replace a working
// installation.
bool is_plausible_dat_file(const fs::path& path)
{
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    if (ec || fs::is_symlink(status) || !fs::is_regular_file(status)) {
        return false;
    }
    const uint64_t size = fs::file_size(path, ec);
    if (ec || size < 64) {
        return false;
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return false;
    }
    return is_plausible_dat2(stream, size) || is_plausible_dat1(stream, size);
}

bool layout_dat_files_plausible(const fs::path& root, const InstallLayout& layout, int32_t game,
    std::string* damaged)
{
    const struct {
        const std::string* name;
        bool required;
    } archives[] = {
        { &layout.master_dat, true },
        { &layout.critter_dat, true },
        { &layout.patch000_dat, is_fallout2(game) },
    };
    for (const auto& archive : archives) {
        if (archive.name->empty()) {
            continue;
        }
        if (!is_plausible_dat_file(root / *archive.name)) {
            if (damaged != nullptr) {
                *damaged = *archive.name;
            }
            return false;
        }
    }
    return true;
}

std::string describe_missing(const InstallLayout& layout, int32_t game)
{
    std::string missing;
    if (layout.master_dat.empty()) {
        missing += "master.dat";
    }
    if (layout.critter_dat.empty()) {
        if (!missing.empty()) {
            missing += ", ";
        }
        missing += "critter.dat";
    }
    if (is_fallout2(game) && layout.patch000_dat.empty()) {
        if (!missing.empty()) {
            missing += ", ";
        }
        missing += "patch000.dat";
    }
    if (layout.data_folder.empty()) {
        if (!missing.empty()) {
            missing += ", ";
        }
        missing += "data folder";
    }
    return missing;
}

// ---------------------------------------------------------------------------
// Configuration files
// ---------------------------------------------------------------------------

const char* language_name(int32_t language)
{
    switch (language) {
    case LAUNCHER_LANGUAGE_FRENCH:
        return "french";
    case LAUNCHER_LANGUAGE_GERMAN:
        return "german";
    case LAUNCHER_LANGUAGE_ITALIAN:
        return "italian";
    case LAUNCHER_LANGUAGE_SPANISH:
        return "spanish";
    case LAUNCHER_LANGUAGE_ENGLISH:
    default:
        return "english";
    }
}

int clamp_int(int value, int minimum, int maximum)
{
    return std::max(minimum, std::min(maximum, value));
}

int volume_to_config(int32_t percent)
{
    int value = clamp_int(percent, 0, 100);
    return (value * 32767 + 50) / 100;
}

bool write_text_file(const fs::path& path, const std::string& contents)
{
    // A fresh temporary name beside the target, created exclusively and
    // never through a link, synced before the rename and with the folder
    // synced after it: a journal state or config that survives a power loss
    // must be the whole file, in the folder that says so.
    for (int attempt = 0; attempt < 100; attempt++) {
        const fs::path temporary = path.string() + ".tmp-" + random_suffix();
        const int fd = open(temporary.string().c_str(),
            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
        if (fd == -1) {
            if (errno == EEXIST) {
                continue;
            }
            return fail("Cannot write " + path.string() + ": " + std::strerror(errno));
        }

        bool ok = true;
        size_t written = 0;
        while (ok && written < contents.size()) {
            const ssize_t chunk = write(fd, contents.data() + written,
                contents.size() - written);
            if (chunk <= 0) {
                ok = false;
            } else {
                written += static_cast<size_t>(chunk);
            }
        }
        if (ok && fsync(fd) != 0) {
            ok = false;
        }
        if (close(fd) != 0) {
            ok = false;
        }

        if (!ok) {
            std::error_code ec;
            fs::remove(temporary, ec);
            return fail("Cannot write " + path.string()
                + ". The device may be out of storage.");
        }

        std::error_code ec;
        fs::rename(temporary, path, ec);
        if (ec) {
            std::error_code remove_ec;
            fs::remove(temporary, remove_ec);
            return fail("Cannot replace " + path.string() + ": " + ec.message());
        }
        sync_directory(path.parent_path());
        return true;
    }
    return fail("Cannot write " + path.string() + ".");
}

std::string build_game_config(const InstallLayout& layout, const LauncherOptions& options)
{
    std::string config;
    config += "; Generated by the Fallout Community Edition launcher.\n";
    config += "\n[system]\n";
    config += "executable=game\n";
    config += "master_dat=" + layout.master_dat + "\n";
    config += "master_patches=" + layout.data_folder + "\n";
    config += "critter_dat=" + layout.critter_dat + "\n";
    config += "critter_patches=" + layout.data_folder + "\n";
    config += std::string("language=") + language_name(options.language) + "\n";
    config += "hashing=1\n";
    config += "splash=0\n";
    config += "\n[preferences]\n";
    config += std::string("subtitles=") + (options.subtitles ? "1" : "0") + "\n";
    config += std::string("running=") + (options.always_run ? "1" : "0") + "\n";
    config += "target_highlight=" + std::to_string(clamp_int(options.target_highlight, 0, 2)) + "\n";
    config += "game_difficulty=" + std::to_string(clamp_int(options.game_difficulty, 0, 2)) + "\n";
    config += "combat_difficulty=" + std::to_string(clamp_int(options.combat_difficulty, 0, 2)) + "\n";
    config += "brightness=1.09\n";
    config += "\n[sound]\n";
    config += std::string("initialize=") + (options.sound ? "1" : "0") + "\n";
    config += std::string("sounds=") + (options.sound ? "1" : "0") + "\n";
    config += std::string("music=") + (options.music ? "1" : "0") + "\n";
    config += std::string("speech=") + (options.speech ? "1" : "0") + "\n";
    config += "master_volume=" + std::to_string(volume_to_config(options.master_volume)) + "\n";
    config += "music_volume=" + std::to_string(volume_to_config(options.music_volume)) + "\n";
    config += "sndfx_volume=" + std::to_string(volume_to_config(options.sfx_volume)) + "\n";
    config += "speech_volume=" + std::to_string(volume_to_config(options.speech_volume)) + "\n";
    config += "music_path1=" + layout.music_path + "\n";
    config += "music_path2=" + layout.music_path + "\n";
    return config;
}

std::string build_resolution_config(const LauncherOptions& options)
{
    int width = clamp_int(options.width, 640, 4096);
    int height = clamp_int(options.height, 480, 4096);

    std::string config;
    config += "; Generated by the Fallout Community Edition launcher.\n";
    config += "\n[MAIN]\n";
    config += "SCR_WIDTH=" + std::to_string(width) + "\n";
    config += "SCR_HEIGHT=" + std::to_string(height) + "\n";
    config += "WINDOWED=0\n";
    config += std::string("SCALE_2X=") + (options.scale_2x ? "1" : "0") + "\n";
    return config;
}

bool write_configs(const fs::path& install_dir, const InstallLayout& layout, const LauncherOptions& options)
{
    const bool fallout2 = is_fallout2(options);
    const char* game_config_name = fallout2 ? "fallout2.cfg" : "fallout.cfg";
    const char* resolution_config_name = fallout2 ? "f2_res.ini" : "f1_res.ini";

    if (!write_text_file(install_dir / game_config_name, build_game_config(layout, options))) {
        return false;
    }
    return write_text_file(install_dir / resolution_config_name, build_resolution_config(options));
}

// ---------------------------------------------------------------------------
// Public API helpers
// ---------------------------------------------------------------------------

bool get_install_info(const fs::path& install_dir, int32_t game, LauncherInstallInfo& info, InstallLayout& layout)
{
    std::memset(&info, 0, sizeof(info));

    std::error_code ec;
    if (!fs::is_directory(install_dir, ec)) {
        return false;
    }

    layout = detect_layout(install_dir);
    info.has_master_dat = !layout.master_dat.empty();
    info.has_critter_dat = !layout.critter_dat.empty();
    info.has_data_folder = !layout.data_folder.empty();
    info.has_patch_dat = !layout.patch000_dat.empty();
    info.has_ce_dat = !layout.ce_dat.empty();
    info.installed = layout_is_complete(layout, game) ? 1 : 0;

    info.has_music = find_child(install_dir, "sound", true).empty() ? 0 : 1;
    if (!layout.data_folder.empty()) {
        info.has_music = find_child(install_dir / layout.data_folder, "sound", true).empty()
            ? info.has_music
            : 1;
    }

    info.has_saves = has_save_files(install_dir) ? 1 : 0;

    uint64_t total = 0;
    if (info.has_master_dat) {
        std::error_code size_ec;
        uint64_t size = fs::file_size(install_dir / layout.master_dat, size_ec);
        if (!size_ec) {
            total += size;
        }
    }
    if (info.has_critter_dat) {
        std::error_code size_ec;
        uint64_t size = fs::file_size(install_dir / layout.critter_dat, size_ec);
        if (!size_ec) {
            total += size;
        }
    }
    for (const std::string& archive : { layout.patch000_dat, layout.ce_dat }) {
        if (archive.empty()) {
            continue;
        }
        std::error_code size_ec;
        uint64_t size = fs::file_size(install_dir / archive, size_ec);
        if (!size_ec) {
            total += size;
        }
    }
    info.data_bytes = static_cast<int64_t>(
        std::min<uint64_t>(total, static_cast<uint64_t>(std::numeric_limits<int64_t>::max())));

    return true;
}

// ---------------------------------------------------------------------------
// Importing a game
// ---------------------------------------------------------------------------

void add_progress(void* context, uint64_t bytes)
{
    (void)context;
    g_progress_done.fetch_add(bytes);
}

// One source of game files: a ZIP read in place, a disc image read by sector,
// or a folder a 7z or RAR archive was unpacked into.
struct Source {
    bool disc = false;
    fs::path folder;
    std::ifstream archive;
    LauncherDiscImage image;
    std::vector<LauncherDiscFile> disc_files;
    std::vector<SourceFile> files;
};

// A folder of the app's own, removed when the import ends whatever its outcome,
// so nothing an image was unpacked from is left behind.
struct TempFolder {
    fs::path path;
    dev_t device = 0;
    ino_t inode = 0;

    bool create()
    {
        std::error_code ec;
        const fs::path root = fs::temp_directory_path(ec);
        if (ec) {
            return fail("Cannot reach the temporary folder.");
        }

        // mkdtemp creates the folder atomically under a name nobody could
        // have pre-created or replaced with a link.
        for (int attempt = 0; attempt < 100; attempt++) {
            std::string pattern = (root / "vaultos-import-XXXXXX").string();
            if (mkdtemp(&pattern[0]) == nullptr) {
                continue;
            }
            path = pattern;
            struct stat info;
            if (lstat(path.string().c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) {
                std::error_code remove_ec;
                fs::remove_all(path, remove_ec);
                path.clear();
                continue;
            }
            device = info.st_dev;
            inode = info.st_ino;
            return true;
        }

        return fail("Cannot create a temporary folder for the disc image.");
    }

    ~TempFolder()
    {
        if (path.empty()) {
            return;
        }
        // Only remove the folder this object created: if the path was
        // replaced meanwhile, whatever sits there now is not ours to delete.
        struct stat info;
        if (lstat(path.string().c_str(), &info) != 0
            || !S_ISDIR(info.st_mode) || info.st_dev != device || info.st_ino != inode) {
            return;
        }
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// Import folders a crash left behind: removed once they are plainly stale, so
// a stopped import does not keep a disc image on the device forever. Only
// folders with the importer's own name shape, and never through a link.
void cleanup_stale_temp_folders()
{
    std::error_code ec;
    const fs::path root = fs::temp_directory_path(ec);
    if (ec) {
        return;
    }
    const std::time_t cutoff = std::time(nullptr) - 24 * 60 * 60;
    fs::directory_iterator iterator(root, ec);
    const fs::directory_iterator last;
    while (!ec && iterator != last) {
        const fs::path path = iterator->path();
        iterator.increment(ec);
        const std::string name = path.filename().string();
        if (name.rfind("vaultos-import-", 0) != 0) {
            continue;
        }
        struct stat info;
        if (lstat(path.string().c_str(), &info) != 0 || !S_ISDIR(info.st_mode)
            || info.st_mtime > cutoff) {
            continue;
        }
        std::error_code remove_ec;
        fs::remove_all(path, remove_ec);
    }
}

bool is_image_name(const std::string& name)
{
    const std::string lower = lower_ascii(name);
    for (const char* extension : { ".cue", ".iso", ".bin", ".img" }) {
        const size_t length = std::strlen(extension);
        if (lower.size() > length && lower.compare(lower.size() - length, length, extension) == 0) {
            return true;
        }
    }
    return false;
}

bool zip_has_master_dat(const std::vector<ZipEntry>& entries)
{
    for (const ZipEntry& entry : entries) {
        const std::string lower = lower_ascii(entry.name);
        const size_t slash = lower.find_last_of('/');
        if ((slash == std::string::npos ? lower : lower.substr(slash + 1)) == "master.dat") {
            return true;
        }
    }
    return false;
}

// Disc images inside a ZIP, best first: CUE sheets (they name their own
// track), then whole images, then bare BINs. Every candidate is tried, so a
// stray or damaged first image does not hide the real one behind it.
std::vector<const ZipEntry*> find_game_images(const std::vector<ZipEntry>& entries)
{
    std::vector<const ZipEntry*> cue;
    std::vector<const ZipEntry*> iso;
    std::vector<const ZipEntry*> img;
    std::vector<const ZipEntry*> bin;

    for (const ZipEntry& entry : entries) {
        if (is_junk_entry(entry.name)) {
            continue;
        }
        const std::string lower = lower_ascii(entry.name);
        const size_t length = lower.size();
        if (length > 4 && lower.compare(length - 4, 4, ".cue") == 0) {
            cue.push_back(&entry);
        } else if (length > 4 && lower.compare(length - 4, 4, ".iso") == 0) {
            iso.push_back(&entry);
        } else if (length > 4 && lower.compare(length - 4, 4, ".img") == 0) {
            img.push_back(&entry);
        } else if (length > 4 && lower.compare(length - 4, 4, ".bin") == 0) {
            bin.push_back(&entry);
        }
    }

    std::vector<const ZipEntry*> images;
    for (const std::vector<const ZipEntry*>* group : { &cue, &iso, &img, &bin }) {
        for (const ZipEntry* entry : *group) {
            if (images.size() < 8) {
                images.push_back(entry);
            }
        }
    }
    return images;
}

// The container is read from the file rather than asked for, so the picker has
// no format of its own and a wrongly named file still lands in the right reader.
enum class Container { Zip, Image, Archive };

bool has_archive_magic(const unsigned char* magic, std::streamsize read)
{
    if (read >= 6 && magic[0] == '7' && magic[1] == 'z' && magic[2] == 0xBC && magic[3] == 0xAF
        && magic[4] == 0x27 && magic[5] == 0x1C) {
        return true; // 7z
    }
    return read >= 7 && std::memcmp(magic, "Rar!\x1A\x07", 6) == 0
        && (magic[6] == 0x00 || magic[6] == 0x01);
}

bool has_zip_magic(const unsigned char* magic, std::streamsize read)
{
    return read >= 4 && magic[0] == 'P' && magic[1] == 'K'
        && ((magic[2] == 0x03 && magic[3] == 0x04)
            || (magic[2] == 0x05 && magic[3] == 0x06)
            || (magic[2] == 0x07 && magic[3] == 0x08));
}

bool has_iso_magic(std::ifstream& stream)
{
    unsigned char descriptor[6] = { 0 };
    // A plain image names itself at sector 16; a raw track puts sync and
    // header bytes in front of every sector.
    const uint64_t offsets[] = { 16ull * 2048 + 1, 16ull * 2352 + 16 + 1,
        16ull * 2352 + 24 + 1 };
    for (uint64_t offset : offsets) {
        stream.clear();
        stream.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        if (!stream) {
            continue;
        }
        stream.read(reinterpret_cast<char*>(descriptor), 5);
        if (stream.gcount() == 5 && std::memcmp(descriptor, "CD001", 5) == 0) {
            return true;
        }
    }
    return false;
}

bool looks_like_cue_sheet(std::ifstream& stream)
{
    stream.clear();
    stream.seekg(0, std::ios::beg);
    if (!stream) {
        return false;
    }
    std::string head(4096, '\0');
    stream.read(&head[0], static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<size_t>(stream.gcount()));
    const std::string upper = upper_ascii(head);
    return upper.find("FILE ") != std::string::npos
        && upper.find("TRACK ") != std::string::npos
        && upper.find("INDEX ") != std::string::npos;
}

// The content decides, the name is only a hint for a file whose content says
// nothing: a 7z renamed .iso, an ISO renamed .zip and a ZIP renamed .7z all
// reach the reader that can actually open them.
Container detect_container(const char* path)
{
    std::ifstream stream(path, std::ios::binary);
    if (stream) {
        unsigned char magic[8] = { 0 };
        stream.read(reinterpret_cast<char*>(magic), sizeof(magic));
        const std::streamsize read = stream.gcount();
        if (has_archive_magic(magic, read)) {
            return Container::Archive;
        }
        if (has_zip_magic(magic, read)) {
            return Container::Zip;
        }
        if (has_iso_magic(stream)) {
            return Container::Image;
        }
        if (looks_like_cue_sheet(stream)) {
            return Container::Image;
        }
    }

    const std::string extension = lower_ascii(fs::path(path).extension().string());
    if (extension == ".iso" || extension == ".img" || extension == ".cue" || extension == ".bin") {
        return Container::Image;
    }
    if (extension == ".7z" || extension == ".rar") {
        return Container::Archive;
    }
    return Container::Zip;
}

// Windows installers cannot be run here: GOG's offline installers are one, and
// they say so rather than failing as an archive that cannot be opened.
bool reject_installer(const char* path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return true; // the archive reader reports a file that cannot be opened
    }

    unsigned char magic[2] = { 0, 0 };
    stream.read(reinterpret_cast<char*>(magic), sizeof(magic));
    if (stream.gcount() == 2 && magic[0] == 'M' && magic[1] == 'Z') {
        return fail("Windows installers cannot be run here. GOG's offline installers are one: unpack them on a computer with innoextract, or import the game CD as an ISO, BIN/CUE or IMG.");
    }

    return true;
}

// A file unpacked from an archive is moved into the installation a block at a
// time, so a large game file never sits in memory whole.
bool copy_source_file(const fs::path& source, const fs::path& destination,
    const fs::path& root = fs::path())
{
    std::error_code ec;
    const fs::file_status source_status = fs::symlink_status(source, ec);
    if (ec || fs::is_symlink(source_status) || !fs::is_regular_file(source_status)) {
        return fail("Cannot read " + source.filename().string() + ".");
    }
    const uint64_t expected = fs::file_size(source, ec);
    if (ec) {
        return fail("Cannot read " + source.filename().string() + ".");
    }

    std::ifstream input(source.string(), std::ios::binary);
    if (!input) {
        return fail("Cannot read " + source.filename().string() + ".");
    }

    if (!root.empty()) {
        if (!ensure_directories_under(root, destination.parent_path())) {
            return false;
        }
    } else {
        fs::create_directories(destination.parent_path(), ec);
        if (ec) {
            return fail("Cannot create " + destination.parent_path().string()
                + ": " + ec.message());
        }
    }

    FILE* output = open_output_no_follow(destination);
    if (output == nullptr) {
        return fail("Cannot write " + destination.string() + ". The device may be out of storage.");
    }

    std::vector<char> block(64 * 1024);
    uint64_t copied = 0;
    bool ok = true;
    while (true) {
        input.read(block.data(), static_cast<std::streamsize>(block.size()));
        const std::streamsize read = input.gcount();
        if (read > 0) {
            if (std::fwrite(block.data(), 1, static_cast<size_t>(read), output)
                != static_cast<size_t>(read)) {
                ok = fail("Cannot write " + destination.string()
                    + ". The device may be out of storage.");
                break;
            }
            copied += static_cast<uint64_t>(read);
            g_progress_done.fetch_add(static_cast<uint64_t>(read));
        }
        if (input.eof()) {
            break;
        }
        if (!input) {
            // A failed read is not the end of the file.
            ok = fail("Cannot read " + source.filename().string() + ".");
            break;
        }
        if (read == 0) {
            break;
        }
    }

    if (!finish_output(output) && ok) {
        ok = fail("Cannot write " + destination.string() + ". The device may be out of storage.");
    }
    if (ok && copied != expected) {
        ok = fail("Cannot read " + source.filename().string()
            + ": it changed while it was being copied.");
    }
    if (!ok) {
        std::error_code remove_ec;
        fs::remove(destination, remove_ec);
    }
    return ok;
}

bool read_source_file(Source& source, const SourceFile& file, const fs::path& destination,
    const fs::path& root)
{
    if (!source.disc) {
        if (!source.folder.empty()) {
            return copy_source_file(source.folder / fs::path(file.name), destination, root);
        }
        return extract_entry(source.archive, *file.zip, destination, root);
    }

    std::string error;
    if (!launcher_disc_extract_under(source.image, source.disc_files[file.disc],
            destination.string().c_str(), root.string().c_str(),
            add_progress, nullptr, &error)) {
        return fail(error.empty() ? "Cannot read " + quote(file.name) + " from the disc image." : error);
    }

    return true;
}

// ---------------------------------------------------------------------------
// Installation transaction
//
// The installation folder is never renamed. A marked journal folder holds the
// new files and the old top-level entries while they are swapped in, so a
// Fallout 1 installation at the root of Documents cannot move or delete the
// Fallout 2 folder, VaultOS data or any other file that shares it. It is made
// beside the installation where that can be written, and inside it otherwise.
//
// States: `staging` while files are written, `commit` once the journal lists
// what will be replaced, `restoring` while an old installation is put back,
// `rollback` once it is back, `committed` once the new one is in place.
// ---------------------------------------------------------------------------

struct InstallEntry {
    std::string name;       // top-level name in the installation
    std::string staged;     // name inside the journal's staging folder
    std::string merge_into; // where the old folder's leftovers are merged
    bool old_existed = false;
};

struct InstallTransaction {
    fs::path root;
    fs::path dir;
    fs::path staging;
    fs::path previous;
    fs::path token_path; // beside the journal, never inside an archive's reach
    std::string token;
    std::vector<InstallEntry> entries;
};

const char* const kTransactionMarker = "VaultOS install transaction";
const char* const kTransactionSuffix = ".vaultos-install";
const char* const kTransactionFolder = ".vaultos-install";

fs::path normalize_install_root(const fs::path& root)
{
    fs::path result = root.lexically_normal();
    while (result != result.root_path() && result.filename().empty()) {
        result = result.parent_path();
    }
    return result;
}

fs::path transaction_path(const fs::path& root)
{
    return root.parent_path() / (root.filename().string() + kTransactionSuffix);
}

std::string read_transaction_state(const fs::path& dir)
{
    std::ifstream stream((dir / "state").string());
    if (!stream) {
        return std::string();
    }

    std::string state;
    std::getline(stream, state);
    return state;
}

// The marker carries a random token whose other copy sits beside the
// journal, under a name an archive is never allowed to plant. A journal a
// crafted archive created can copy the marker text, which is public, but it
// cannot know the token, so recovery can tell its own journal from a plant
// before it deletes or restores anything.
std::string read_marker_token(const fs::path& dir)
{
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(dir / "marker", ec);
    if (ec || fs::is_symlink(status) || !fs::is_regular_file(status)) {
        return std::string();
    }
    std::ifstream stream((dir / "marker").string());
    std::string line;
    if (!std::getline(stream, line) || line != kTransactionMarker) {
        return std::string();
    }
    std::string token;
    if (!std::getline(stream, token)) {
        return std::string();
    }
    return token;
}

bool is_transaction_dir(const fs::path& dir)
{
    std::ifstream stream((dir / "marker").string());
    if (!stream) {
        return false;
    }

    std::string line;
    std::getline(stream, line);
    return line == kTransactionMarker;
}

fs::path transaction_token_path(const fs::path& dir)
{
    return fs::path(dir.string() + ".token");
}

bool transaction_is_authenticated(const InstallTransaction& txn)
{
    const std::string marker_token = read_marker_token(txn.dir);
    if (marker_token.size() < 16) {
        return false;
    }
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(txn.token_path, ec);
    if (ec || fs::is_symlink(status) || !fs::is_regular_file(status)) {
        return false;
    }
    std::ifstream stream(txn.token_path.string());
    std::string stored;
    if (!std::getline(stream, stored)) {
        return false;
    }
    return stored == marker_token;
}

// A journal name is one entry of the installation folder. Nothing that names a
// deeper path, or the path above it, is something the launcher writes, and a
// control character would break the line the entry is written on.
bool is_plain_name(const std::string& name)
{
    if (name.empty() || name == "." || name == "..") {
        return false;
    }
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) {
        return false;
    }
    if (name.back() == '.' || name.back() == ' '
        || name.find(':') != std::string::npos) {
        return false;
    }
    return std::none_of(name.begin(), name.end(), [](unsigned char character) {
        return character < 0x20 || character == 0x7F;
    });
}

// A name no installation keeps, whichever game is installed: Fallout 2's patch
// archive makes a Fallout 1 game crash, so it is never carried back.
bool is_dropped_name(const std::string& name)
{
    return lower_ascii(name) == "patch000.dat";
}

// Whether the new installation carries a file of this name. On a device that
// ignores case an old `Notes.txt` and a new `notes.txt` are one file, and the
// new one wins rather than being overwritten by the old.
bool staged_entry_named(const std::vector<InstallEntry>& entries, const std::string& name)
{
    const std::string lower = lower_ascii(name);
    return std::any_of(entries.begin(), entries.end(), [&lower](const InstallEntry& entry) {
        return !entry.staged.empty() && lower_ascii(entry.name) == lower;
    });
}

// A journal target is a path inside the installation folder, never above it.
bool is_plain_target(const std::string& target)
{
    if (target.empty()) {
        return true;
    }

    size_t start = 0;
    while (true) {
        const size_t slash = target.find('/', start);
        const std::string part = slash == std::string::npos
            ? target.substr(start)
            : target.substr(start, slash - start);
        if (part.empty() || part == "." || part == ".."
            || part.find('\\') != std::string::npos) {
            return false;
        }
        if (slash == std::string::npos) {
            return true;
        }
        start = slash + 1;
    }
}

bool write_entries(const fs::path& path, const std::vector<InstallEntry>& entries)
{
    std::ostringstream text;
    text << "entries " << entries.size() << '\n';
    for (const InstallEntry& entry : entries) {
        text << (entry.old_existed ? 1 : 0) << ' '
             << std::quoted(entry.name) << ' '
             << std::quoted(entry.staged) << ' '
             << std::quoted(entry.merge_into) << '\n';
    }
    return write_text_file(path, text.str());
}

// The most entries a transaction may journal. Preparing refuses more than
// this, so a journal this launcher wrote can always be read back.
const size_t kMaxTransactionEntries = 65536;

bool read_entries(const fs::path& path, std::vector<InstallEntry>& entries)
{
    std::error_code ec;
    const uint64_t file_size = fs::file_size(path, ec);
    if (ec || file_size > 16ull * 1024 * 1024) {
        return false;
    }
    std::ifstream stream(path.string());
    if (!stream) {
        return false;
    }

    // The count is what lets a journal cut short by a damaged write tell itself
    // apart from a complete one. Restoring only the entries that survived would
    // drop the rest of the old installation when the folder is removed.
    std::string header;
    if (!std::getline(stream, header)) {
        return false;
    }

    std::istringstream head(header);
    std::string label;
    size_t count = 0;
    std::string extra;
    if (!(head >> label >> count) || (head >> extra) || label != "entries"
        || count == 0 || count > kMaxTransactionEntries) {
        return false;
    }

    std::unordered_set<std::string> seen;
    std::string line;
    while (std::getline(stream, line)) {
        if (line.empty()) {
            return false;
        }
        std::istringstream reader(line);
        int old_existed = 0;
        InstallEntry entry;
        if (!(reader >> old_existed >> std::quoted(entry.name)
                >> std::quoted(entry.staged) >> std::quoted(entry.merge_into))
            || (reader >> extra)) {
            return false;
        }
        if (old_existed != 0 && old_existed != 1) {
            return false;
        }
        if (!is_plain_name(entry.name)
            || (!entry.staged.empty() && !is_plain_name(entry.staged))
            || !is_plain_target(entry.merge_into)) {
            return false;
        }
        // A journal never names the other game, the app's folder, the
        // backups or another journal, and never merges anywhere but its own
        // entry or the save folder an old layout is migrated into. The one
        // reserved name it may carry is that old root savegame folder.
        const bool savegame_migration = lower_ascii(entry.name) == "savegame"
            && entry.staged.empty()
            && lower_ascii(entry.merge_into).size() > 9
            && lower_ascii(entry.merge_into).compare(
                   lower_ascii(entry.merge_into).size() - 9, 9, "/savegame") == 0;
        if (is_reserved_name(entry.name) && !savegame_migration) {
            return false;
        }
        if (!entry.merge_into.empty() && entry.merge_into != entry.name
            && !savegame_migration) {
            return false;
        }
        if (!entry.staged.empty() && entry.staged != entry.name) {
            return false;
        }
        if (!seen.insert(collision_key(entry.name)).second) {
            return false;
        }
        entry.old_existed = old_existed != 0;
        // A new entry always has a staged copy; without one there is nothing to
        // compare an old copy against before the installed path is cleared.
        if (!entry.old_existed && entry.staged.empty()) {
            return false;
        }
        entries.push_back(std::move(entry));
        if (entries.size() > count) {
            return false;
        }
    }

    if (stream.bad()) {
        return false;
    }

    return entries.size() == count;
}

// Removes a journal folder, its staging and its previous copies. The marker
// goes last, so a process or a power loss that stops the removal early leaves a
// folder the next recovery still recognises instead of one it must refuse.
bool remove_transaction_dir(const fs::path& dir, std::string* error,
    const fs::path& token_path = fs::path())
{
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(dir, ec);
    if (!ec && fs::is_symlink(status)) {
        if (error != nullptr) {
            *error = dir.string() + " is a link, not an installation journal. It was left untouched.";
        }
        return false;
    }
    ec.clear();

    for (const char* name : { "staging", "previous", "entries", "entries.tmp",
             "state", "state.tmp", "marker.tmp" }) {
        ec.clear();
        fs::remove_all(dir / name, ec);
        if (ec) {
            if (error != nullptr) {
                *error = "Cannot remove " + (dir / name).string() + ": " + ec.message();
            }
            return false;
        }
    }

    ec.clear();
    fs::remove_all(dir / "marker", ec);
    if (ec) {
        if (error != nullptr) {
            *error = "Cannot remove " + (dir / "marker").string() + ": " + ec.message();
        }
        return false;
    }

    ec.clear();
    fs::remove(dir, ec);
    if (ec) {
        if (error != nullptr) {
            *error = "Cannot remove " + dir.string() + ": " + ec.message();
        }
        return false;
    }

    if (!token_path.empty()) {
        ec.clear();
        const fs::file_status token_status = fs::symlink_status(token_path, ec);
        if (!ec && !fs::is_symlink(token_status) && fs::is_regular_file(token_status)) {
            fs::remove(token_path, ec);
        }
    }
    sync_directory(dir.parent_path());
    return true;
}

bool move_entry(const fs::path& from, const fs::path& to, const std::string& action)
{
    std::error_code ec;
    fs::rename(from, to, ec);
    if (ec) {
        return fail("Cannot " + action + " " + from.string() + ": " + ec.message());
    }
    sync_directory(from.parent_path());
    if (to.parent_path() != from.parent_path()) {
        sync_directory(to.parent_path());
    }
    return true;
}

// Copies what the new folder does not have from the old one: the saves, the
// backups the player made and the language packs they installed. A link is
// never followed, and a file the new installation carries keeps its version.
//
// An untouched top-level entry (nothing staged in its place) is renamed
// back whole, so a symlink, a FIFO, timestamps, permissions and hardlinks
// survive and no free space is needed for a copy. Anything merged into a
// staged folder is copied instead, never renamed out of the journal: if
// the commit then fails, rollback deletes the staged folder and restores
// the old one from the journal, and a renamed save would be deleted with
// the staged folder while its journal copy was already gone.
bool copy_file_preserving(const fs::path& source, const fs::path& target)
{
    struct stat info;
    if (lstat(source.string().c_str(), &info) != 0) {
        return fail("Cannot read " + source.string() + ".");
    }
    std::ifstream input(source.string(), std::ios::binary);
    if (!input) {
        return fail("Cannot read " + source.string() + ".");
    }
    FILE* output = open_output_no_follow(target);
    if (output == nullptr) {
        return fail("Cannot write " + target.string() + ". The device may be out of storage.");
    }
    std::vector<char> block(64 * 1024);
    uint64_t copied = 0;
    bool ok = true;
    while (true) {
        input.read(block.data(), static_cast<std::streamsize>(block.size()));
        const std::streamsize read = input.gcount();
        if (read > 0) {
            if (std::fwrite(block.data(), 1, static_cast<size_t>(read), output)
                != static_cast<size_t>(read)) {
                ok = fail("Cannot write " + target.string()
                    + ". The device may be out of storage.");
                break;
            }
            copied += static_cast<uint64_t>(read);
        }
        if (input.eof()) {
            break;
        }
        if (!input) {
            ok = fail("Cannot read " + source.string() + ".");
            break;
        }
        if (read == 0) {
            break;
        }
    }
    if (ok && copied != static_cast<uint64_t>(info.st_size)) {
        ok = fail("Cannot read " + source.string() + ": it changed while it was being copied.");
    }
    if (!finish_output(output) && ok) {
        ok = fail("Cannot write " + target.string() + ". The device may be out of storage.");
    }
    if (!ok) {
        std::error_code ec;
        fs::remove(target, ec);
        return false;
    }
    chmod(target.string().c_str(), info.st_mode & 0777);
    const struct timespec times[2] = {
        { info.st_mtime, 0 }, { info.st_mtime, 0 } };
    utimensat(AT_FDCWD, target.string().c_str(), times, 0);
    return true;
}

bool merge_missing(const fs::path& source, const fs::path& target, int depth = 0,
    bool allow_rename = false)
{
    if (depth > 64) {
        return fail("Cannot merge " + source.string() + ": it nests too deeply.");
    }
    std::error_code ec;
    const fs::file_status source_status = fs::symlink_status(source, ec);
    if (ec) {
        if (ec == std::errc::no_such_file_or_directory) {
            return true;
        }
        return fail("Cannot inspect " + source.string() + ": " + ec.message());
    }
    ec.clear();
    const fs::file_status target_status = fs::symlink_status(target, ec);
    const bool target_exists = !ec;
    ec.clear();

    if (!target_exists && allow_rename) {
        // Nothing staged in its place: move the old entry itself, whatever
        // it is. Renaming a FIFO or a link never opens it, so it cannot
        // hang or point the merge outside the installation. Rollback finds
        // it already back in place and leaves it there.
        fs::create_directories(target.parent_path(), ec);
        if (ec) {
            return fail("Cannot create " + target.parent_path().string()
                + ": " + ec.message());
        }
        return move_entry(source, target, "restore");
    }

    if (fs::is_symlink(source_status)) {
        if (target_exists) {
            return true; // the new installation's version wins
        }
        fs::create_directories(target.parent_path(), ec);
        if (ec) {
            return fail("Cannot create " + target.parent_path().string()
                + ": " + ec.message());
        }
        const fs::path link_target = fs::read_symlink(source, ec);
        if (ec) {
            return fail("Cannot read the link " + source.string() + ": " + ec.message());
        }
        fs::create_symlink(link_target, target, ec);
        if (ec) {
            return fail("Cannot restore the link " + target.string() + ": " + ec.message());
        }
        return true;
    }

    if (!fs::is_directory(source_status)) {
        if (target_exists) {
            return true; // the new installation's version wins
        }
        fs::create_directories(target.parent_path(), ec);
        if (ec) {
            return fail("Cannot create " + target.parent_path().string()
                + ": " + ec.message());
        }
        if (fs::is_regular_file(source_status)) {
            return copy_file_preserving(source, target);
        }
        struct stat info;
        if (lstat(source.string().c_str(), &info) == 0 && S_ISFIFO(info.st_mode)) {
            if (mkfifo(target.string().c_str(), info.st_mode & 0777) != 0) {
                return fail("Cannot restore " + target.string() + ".");
            }
            return true;
        }
        return fail("Cannot merge " + source.string()
            + ": it is not a regular file. Remove it and try again.");
    }

    if (!target_exists) {
        fs::create_directories(target, ec);
        if (ec) {
            return fail("Cannot create " + target.string() + ": " + ec.message());
        }
    } else if (fs::is_symlink(target_status) || !fs::is_directory(target_status)) {
        // The new installation carries a file where the old one had a folder.
        // For the save folder that must never win over the player's saves;
        // anywhere else the new file wins and there is nothing to merge into.
        if (lower_ascii(source.filename().string()) == "savegame") {
            return fail("Cannot keep the saved games: a file is where "
                + target.string() + " belongs.");
        }
        return true;
    }

    fs::directory_iterator child(source, ec);
    const fs::directory_iterator last;
    while (!ec && child != last) {
        const fs::path path = child->path();
        child.increment(ec);
        // Merge into the spelling the new folder already uses, so `Text`
        // and `text` do not split into two folders on a case-sensitive
        // volume.
        std::string name = path.filename().string();
        const std::string existing = find_child(target, name, true);
        const std::string existing_file = existing.empty()
            ? find_child(target, name, false) : std::string();
        if (!existing.empty()) {
            name = existing;
        } else if (!existing_file.empty()) {
            name = existing_file;
        }
        if (!merge_missing(path, target / name, depth + 1, false)) {
            return false;
        }
    }
    if (ec) {
        return fail("Cannot read " + source.string() + ": " + ec.message());
    }

    return true;
}

// Puts the old installation back: the new entries that were moved in are
// removed, then the old ones are moved out of the journal. `restoring` is
// written once the new entries are gone, so a crash part way can resume without
// clearing the same paths again.
bool rollback_transaction(InstallTransaction& txn)
{
    std::error_code ec;
    const std::string state = read_transaction_state(txn.dir);

    if (state != "restoring") {
        for (const InstallEntry& entry : txn.entries) {
            if (entry.old_existed || entry.staged.empty()) {
                continue;
            }

            ec.clear();
            if (fs::exists(txn.staging / entry.staged, ec)) {
                ec.clear();
                continue; // still staged, so it was never moved in
            }
            ec.clear();

            fs::remove_all(txn.root / entry.name, ec);
            if (ec) {
                return fail("Cannot clear " + (txn.root / entry.name).string() + ": " + ec.message());
            }
        }

        if (!write_text_file(txn.dir / "state", "restoring\n")) {
            return false;
        }
    }

    for (const InstallEntry& entry : txn.entries) {
        if (!entry.old_existed) {
            continue;
        }

        const fs::path old_path = txn.previous / entry.name;
        const fs::path current = txn.root / entry.name;

        ec.clear();
        if (!fs::exists(old_path, ec)) {
            ec.clear();
            continue; // restored by an earlier run
        }
        ec.clear();

        fs::remove_all(current, ec);
        if (ec) {
            return fail("Cannot clear " + current.string() + ": " + ec.message());
        }
        if (!move_entry(old_path, current, "restore")) {
            return false;
        }
    }

    // The restored entries have to be on the disk before the state that says
    // they are, or a power loss can report a finished rollback the folder does
    // not hold.
    sync_directory(txn.root);

    if (!write_text_file(txn.dir / "state", "rollback\n")) {
        return false;
    }

    std::string cleanup_error;
    if (!remove_transaction_dir(txn.dir, &cleanup_error, txn.token_path)) {
        return fail(cleanup_error);
    }

    return true;
}

bool read_and_check_entries(InstallTransaction& txn)
{
    if (!read_entries(txn.dir / "entries", txn.entries)) {
        return fail("The installation journal in " + txn.dir.string()
            + " cannot be read, so the installation it holds was left untouched.");
    }
    return true;
}

// Finishes or rolls back an installation the app stopped before it ended,
// decided by the state the journal last reached.
bool recover_transaction(InstallTransaction& txn)
{
    std::error_code ec;

    const fs::file_status dir_status = fs::symlink_status(txn.dir, ec);
    if (!ec && fs::is_symlink(dir_status)) {
        return fail(txn.dir.string()
            + " is a link, not an installation journal. It was left untouched.");
    }
    ec.clear();

    if (!is_transaction_dir(txn.dir)) {
        const fs::file_status status = fs::symlink_status(txn.dir, ec);
        if (ec) {
            return fail("Cannot inspect " + txn.dir.string() + ": " + ec.message());
        }

        if (fs::is_directory(status) && !fs::is_symlink(status)) {
            // A kill between creating the folder and writing its marker leaves
            // an empty folder, which holds nothing of the player's.
            ec.clear();
            if (fs::is_empty(txn.dir, ec) && !ec) {
                ec.clear();
                fs::remove(txn.dir, ec);
                if (ec) {
                    return fail("Cannot remove " + txn.dir.string() + ": " + ec.message());
                }
                return true;
            }
        }

        return fail(txn.dir.string()
            + " is not an installation journal this launcher wrote. It was left untouched.");
    }

    const std::string state = read_transaction_state(txn.dir);

    if (state == "committed") {
        if (!fs::exists(txn.root, ec)) {
            return fail("The installation journal in " + txn.dir.string()
                + " says the installation finished, but " + txn.root.string()
                + " is missing. Its files are kept at " + txn.dir.string() + ".");
        }
        ec.clear();

        std::string cleanup_error;
        if (!remove_transaction_dir(txn.dir, &cleanup_error, txn.token_path)) {
            return fail(cleanup_error);
        }
        return true;
    }

    if (state == "rollback") {
        // The old installation was already restored; only the journal is left.
        std::string cleanup_error;
        if (!remove_transaction_dir(txn.dir, &cleanup_error, txn.token_path)) {
            return fail(cleanup_error);
        }
        return true;
    }

    if (state.empty() || state == "staging") {
        if (fs::exists(txn.previous, ec)) {
            return fail("The installation journal in " + txn.dir.string()
                + " holds an old copy but does not say how to put it back. It was left untouched.");
        }
        ec.clear();

        std::string cleanup_error;
        if (!remove_transaction_dir(txn.dir, &cleanup_error, txn.token_path)) {
            return fail(cleanup_error);
        }
        return true;
    }

    if (state != "commit" && state != "restoring") {
        return fail("The installation journal in " + txn.dir.string()
            + " carries a state this launcher does not know. It was left untouched.");
    }

    // Rolling back deletes and replaces entries in the installation, so it
    // only happens for a journal this launcher can prove it wrote. A journal
    // planted by a crafted archive (or left by a version before tokens)
    // is refused and kept exactly as found.
    if (!transaction_is_authenticated(txn)) {
        return fail("The installation journal in " + txn.dir.string()
            + " cannot be verified as one this launcher wrote, so nothing was "
              "changed. It was left untouched; if you did not interrupt an "
              "installation, remove that folder and try again.");
    }

    if (!read_and_check_entries(txn)) {
        return false;
    }

    if (!rollback_transaction(txn)) {
        return fail(last_error_text() + " The old installation is kept at "
            + txn.dir.string() + ".");
    }

    return true;
}

bool begin_transaction(const fs::path& root, InstallTransaction& txn)
{
    txn = InstallTransaction();
    txn.root = normalize_install_root(root);
    txn.dir = transaction_path(txn.root);
    txn.staging = txn.dir / "staging";
    txn.previous = txn.dir / "previous";
    txn.token_path = transaction_token_path(txn.dir);

    std::error_code ec;
    const bool exists = fs::exists(txn.dir, ec);
    if (ec) {
        return fail("Cannot inspect " + txn.dir.string() + ": " + ec.message());
    }

    if (exists && !recover_transaction(txn)) {
        return false;
    }

    ec.clear();
    bool created = fs::create_directory(txn.dir, ec);
    if (!created && ec) {
        txn.dir = txn.root / kTransactionFolder;
        txn.staging = txn.dir / "staging";
        txn.previous = txn.dir / "previous";
        txn.token_path = transaction_token_path(txn.dir);

        ec.clear();
        const bool inner = fs::exists(txn.dir, ec);
        if (ec) {
            return fail("Cannot inspect " + txn.dir.string() + ": " + ec.message());
        }

        if (inner && !recover_transaction(txn)) {
            return false;
        }

        ec.clear();
        created = fs::create_directory(txn.dir, ec);
    }

    if (!created) {
        return fail("Cannot create " + txn.dir.string() + ": "
            + (ec ? ec.message() : std::string("the folder already exists")) + ".");
    }

    // The token's other copy goes beside the journal under a reserved name
    // before the marker that carries it, so a crash between the two leaves a
    // journal recovery will refuse rather than one it might trust.
    txn.token = random_suffix() + random_suffix();
    if (!write_text_file(txn.token_path, txn.token + "\n")
        || !write_text_file(txn.dir / "marker",
               std::string(kTransactionMarker) + "\n" + txn.token + "\n")
        || !write_text_file(txn.dir / "state", "staging\n")) {
        std::string cleanup_error;
        remove_transaction_dir(txn.dir, &cleanup_error, txn.token_path);
        return false;
    }
    sync_directory(txn.dir.parent_path());

    fs::create_directories(txn.staging, ec);
    if (ec) {
        fail("Cannot create " + txn.dir.string() + ": " + ec.message());
        std::string cleanup_error;
        remove_transaction_dir(txn.dir, &cleanup_error, txn.token_path);
        return false;
    }
    sync_directory(txn.dir);

    return true;
}

bool transaction_has_entry(const std::vector<InstallEntry>& entries, const std::string& name)
{
    return std::any_of(entries.begin(), entries.end(), [&name](const InstallEntry& entry) {
        return lower_ascii(entry.name) == lower_ascii(name);
    });
}

// Writes what the commit will replace: every staged top-level entry, the
// known game entries an old installation may hold that the new one does not
// carry, and an old root savegame folder being migrated. Anything else in
// the installation folder is not the installer's to move: it stays exactly
// where it is, however large, and a link or FIFO among it is never touched.
bool prepare_entries(InstallTransaction& txn, int32_t game)
{
    std::error_code ec;

    // Names the launcher never replaces: the other game, the app's own folder
    // and the player's backups stay where they are, so a Fallout 1 install does
    // not move or copy a Fallout 2 installation that shares Documents. A journal
    // inside the installation is never one of its entries.
    const std::string journal = txn.dir.parent_path() == txn.root
        ? lower_ascii(txn.dir.filename().string())
        : std::string();
    auto reserved = [journal](const std::string& name) {
        return is_reserved_name(name)
            || (!journal.empty() && lower_ascii(name) == journal);
    };

    // What the installation already spells, by lower case name: a CD-era `Data`
    // and a new `data` are one folder on a device that ignores case, and two on
    // one that does not, so the old spelling is moved aside under its own name.
    // Two existing spellings of one name are refused rather than merged by
    // guesswork, when the install would replace that name.
    std::vector<std::pair<std::string, std::string>> existing_names;
    fs::directory_iterator scan(txn.root, ec);
    const fs::directory_iterator last;
    while (!ec && scan != last) {
        const std::string actual = scan->path().filename().string();
        scan.increment(ec);
        existing_names.push_back({ lower_ascii(actual), actual });
    }
    if (ec) {
        return fail("Cannot read " + txn.root.string() + ": " + ec.message());
    }

    ec.clear();
    fs::directory_iterator staged(txn.staging, ec);
    while (!ec && staged != last) {
        const fs::path path = staged->path();
        staged.increment(ec);
        const std::string name = path.filename().string();
        if (!is_plain_name(name)) {
            return fail("The installation holds a name it cannot write down: " + name + ".");
        }
        if (reserved(name)) {
            continue;
        }

        ec.clear();
        const bool directory = fs::is_directory(path, ec);
        if (ec) {
            return fail("Cannot inspect " + path.string() + ": " + ec.message());
        }
        ec.clear();

        std::vector<std::string> spellings;
        for (const auto& pair : existing_names) {
            if (pair.first == lower_ascii(name)) {
                spellings.push_back(pair.second);
            }
        }
        if (spellings.size() > 1) {
            return fail("The installation folder holds both " + quote(spellings[0])
                + " and " + quote(spellings[1])
                + ", which are the same name on this device. "
                  "Remove one and try again.");
        }
        const std::string actual = spellings.empty() ? std::string() : spellings.front();

        if (!actual.empty() && actual != name) {
            txn.entries.push_back({ actual, std::string(),
                directory ? name : std::string(), true });
        }

        txn.entries.push_back({ name, name, directory ? name : std::string(),
            !actual.empty() && actual == name });
    }
    if (ec) {
        return fail("Cannot read " + txn.staging.string() + ": " + ec.message());
    }

    // Known game entries the new installation does not carry: an old sound
    // tree (the music), an old config, a patch archive. They are journalled
    // so the commit can merge or restore them; everything else stays put.
    const char* const known_names[] = {
        "master.dat", "critter.dat", "patch000.dat", "ce.dat", "data", "sound",
        "fallout.cfg", "fallout2.cfg", "f1_res.ini", "f2_res.ini",
    };
    for (const char* known : known_names) {
        if (transaction_has_entry(txn.entries, known)) {
            continue;
        }
        std::vector<std::string> spellings;
        for (const auto& pair : existing_names) {
            if (pair.first == known) {
                spellings.push_back(pair.second);
            }
        }
        if (spellings.size() > 1) {
            return fail("The installation folder holds two spellings of "
                + quote(known) + ". Remove one and try again.");
        }
        if (spellings.empty()) {
            continue;
        }
        const std::string name = spellings.front();
        // Fallout 2's patch archive must not survive in a Fallout 1 folder,
        // and is not merged back; every other known entry is.
        const bool dropped = game == LAUNCHER_GAME_FALLOUT1
            && lower_ascii(name) == "patch000.dat";
        ec.clear();
        const bool directory = fs::is_directory(txn.root / name, ec);
        ec.clear();
        txn.entries.push_back({ name, std::string(),
            (!dropped && directory) ? name : std::string(), true });
    }

    // An older layout kept the saves at the root, under whatever spelling:
    // merged into the folder the new layout reads rather than left behind.
    const std::string new_saves = savegame_root(txn.staging).lexically_relative(txn.staging).generic_string();
    if (!new_saves.empty() && lower_ascii(new_saves) != "savegame") {
        for (const auto& pair : existing_names) {
            if (pair.first != "savegame" || transaction_has_entry(txn.entries, pair.second)) {
                continue;
            }
            ec.clear();
            if (!fs::is_directory(txn.root / pair.second, ec) || ec) {
                ec.clear();
                continue;
            }
            txn.entries.push_back({ pair.second, std::string(), new_saves, true });
            break;
        }
    }

    std::sort(txn.entries.begin(), txn.entries.end(),
        [](const InstallEntry& left, const InstallEntry& right) {
            return lower_ascii(left.name) < lower_ascii(right.name);
        });

    if (txn.entries.empty() || txn.entries.size() > kMaxTransactionEntries) {
        return fail("This installation holds too many top-level entries to replace safely.");
    }

    if (!write_entries(txn.dir / "entries", txn.entries)) {
        return false;
    }
    sync_directory(txn.dir);
    return write_text_file(txn.dir / "state", "commit\n");
}

enum class CommitResult {
    Ok,
    Failed,
};

CommitResult rollback_after_failure(InstallTransaction& txn, const std::string& reason)
{
    const std::string message = reason.empty()
        ? "The installation could not be completed."
        : reason;

    if (!rollback_transaction(txn)) {
        fail(message + " The old installation is kept at " + txn.dir.string()
            + " but could not be restored automatically.");
    } else {
        fail(message);
    }

    return CommitResult::Failed;
}

// Swaps the staged installation in: the old top-level entries go to the
// journal, the new ones come out of it, what the new one does not carry is
// merged back, and only then is the commit written. Any failure before that
// point rolls the old installation back.
// Syncs every folder of a tree, deepest first is unnecessary: each folder's
// entries are pushed to disk before the journal state that relies on them.
void sync_directory_tree(const fs::path& root)
{
    std::error_code ec;
    fs::recursive_directory_iterator iterator(root, ec);
    const fs::recursive_directory_iterator last;
    size_t count = 0;
    while (!ec && iterator != last && count < 100000) {
        const fs::path path = iterator->path();
        std::error_code type_ec;
        const bool directory = iterator->is_directory(type_ec);
        iterator.increment(ec);
        if (!type_ec && directory) {
            sync_directory(path);
            count++;
        }
    }
    sync_directory(root);
}

CommitResult commit_transaction(InstallTransaction& txn, int32_t game)
{
    std::error_code ec;
    sync_directory_tree(txn.staging);
    fs::create_directories(txn.previous, ec);
    if (ec) {
        return rollback_after_failure(txn, "Cannot create " + txn.previous.string()
                + ": " + ec.message());
    }

    for (const InstallEntry& entry : txn.entries) {
        if (!entry.old_existed) {
            continue;
        }
        if (!move_entry(txn.root / entry.name, txn.previous / entry.name, "keep")) {
            return rollback_after_failure(txn, last_error_text());
        }
    }

    for (const InstallEntry& entry : txn.entries) {
        if (entry.staged.empty()) {
            continue;
        }
        if (!move_entry(txn.staging / entry.staged, txn.root / entry.name, "install")) {
            return rollback_after_failure(txn, last_error_text());
        }
    }

    for (const InstallEntry& entry : txn.entries) {
        if (!entry.old_existed) {
            continue;
        }

        ec.clear();
        const fs::path source = txn.previous / entry.name;
        const fs::file_status status = fs::symlink_status(source, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) {
            return rollback_after_failure(txn, "Cannot inspect " + source.string()
                    + ": " + ec.message());
        }
        if (ec) {
            ec.clear();
            continue; // already merged or restored by an earlier step
        }
        if (is_dropped_name(entry.name) && game == LAUNCHER_GAME_FALLOUT1
            && entry.staged.empty()) {
            continue; // Fallout 2's patch archive, dropped with the journal
        }
        if (!fs::is_directory(status) || fs::is_symlink(status)) {
            // A file, link or special file the new installation does not
            // carry is put back by rename rather than dropped with the old
            // copy; one it does carry keeps the new version.
            if (entry.staged.empty() && !staged_entry_named(txn.entries, entry.name)) {
                ec.clear();
                if (!fs::exists(txn.root / entry.name, ec)) {
                    if (!move_entry(txn.previous / entry.name, txn.root / entry.name, "restore")) {
                        return rollback_after_failure(txn, last_error_text());
                    }
                }
            }
            continue;
        }

        const fs::path target = entry.merge_into.empty()
            ? txn.root / entry.name
            : txn.root / fs::path(entry.merge_into);
        const bool untouched = entry.staged.empty()
            && !staged_entry_named(txn.entries, entry.name)
            && target == txn.root / entry.name;
        if (!merge_missing(source, target, 0, untouched)) {
            return rollback_after_failure(txn, last_error_text());
        }
    }

    const InstallLayout layout = detect_layout(txn.root);
    if (!layout_is_complete(layout, game)) {
        return rollback_after_failure(txn, "Some game files are missing after installation: "
                + describe_missing(layout, game) + ".");
    }

    {
        std::string damaged;
        if (!layout_dat_files_plausible(txn.root, layout, game, &damaged)) {
            return rollback_after_failure(txn, "The game data in " + damaged
                + " is damaged, so the previous installation was kept.");
        }
    }

    if (!ensure_save_directories(txn.root)) {
        return rollback_after_failure(txn, last_error_text());
    }

    // The new files have to be on the disk before the journal says the commit
    // happened, or recovery can finish an installation whose renames never
    // reached it and delete the only old copy.
    sync_directory(txn.root);

    if (!write_text_file(txn.dir / "state", "committed\n")) {
        return rollback_after_failure(txn, last_error_text());
    }

    // The installation is committed. If the cleanup cannot finish, the marker
    // and the committed state stay behind and the next recovery removes them.
    std::string cleanup_error;
    remove_transaction_dir(txn.dir, &cleanup_error, txn.token_path);

    return CommitResult::Ok;
}

bool recover_install(const fs::path& root)
{
    const fs::path normalized = normalize_install_root(root);
    InstallTransaction txn;
    txn.root = normalized;
    txn.dir = transaction_path(normalized);
    txn.staging = txn.dir / "staging";
    txn.previous = txn.dir / "previous";
    txn.token_path = transaction_token_path(txn.dir);

    std::error_code ec;
    bool exists = fs::exists(txn.dir, ec);
    if (ec) {
        return fail("Cannot inspect " + txn.dir.string() + ": " + ec.message());
    }

    if (!exists) {
        // A token with no journal is the remains of a finished cleanup.
        std::error_code token_ec;
        const fs::file_status token_status = fs::symlink_status(txn.token_path, token_ec);
        if (!token_ec && !fs::is_symlink(token_status)
            && fs::is_regular_file(token_status)) {
            fs::remove(txn.token_path, token_ec);
        }
        txn.dir = normalized / kTransactionFolder;
        txn.staging = txn.dir / "staging";
        txn.previous = txn.dir / "previous";
        txn.token_path = transaction_token_path(txn.dir);

        ec.clear();
        exists = fs::exists(txn.dir, ec);
        if (ec) {
            return fail("Cannot inspect " + txn.dir.string() + ": " + ec.message());
        }

        if (!exists) {
            return true;
        }
    }

    return recover_transaction(txn);
}

// Defence in depth against a caller handing the installer a folder that is
// not an installation folder: the filesystem root, the home folder, or a
// link to somewhere else must never have its top-level entries journalled.
bool check_install_root(const fs::path& root)
{
    const fs::path normalized = normalize_install_root(root);
    if (normalized.empty() || normalized == normalized.root_path()
        || normalized.filename().empty()
        || normalized.parent_path() == normalized.root_path()) {
        return fail("That folder cannot be used as an installation folder.");
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr && home[0] != '\0'
        && normalize_install_root(fs::path(home)) == normalized) {
        return fail("That folder cannot be used as an installation folder.");
    }
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(normalized, ec);
    if (!ec && fs::is_symlink(status)) {
        return fail("The installation folder is a link, which is not supported.");
    }
    if (is_journal_name(normalized.filename().string())) {
        return fail("That folder cannot be used as an installation folder.");
    }
    return true;
}

// Whether an archive entry would land on the player's saves or on a journal
// name, in any spelling: `data/SAVEGAME` as a file, `SAVEGAME.previous`,
// `Fallout2.vaultos-install`, and the like are never installation data.
bool is_save_adjacent(const std::string& lower_relative)
{
    size_t start = 0;
    int depth = 0;
    while (start <= lower_relative.size() && depth < 3) {
        const size_t slash = lower_relative.find('/', start);
        const std::string part = slash == std::string::npos
            ? lower_relative.substr(start)
            : lower_relative.substr(start, slash - start);
        if (is_journal_name(part)) {
            return true;
        }
        if (part == "savegame" || part.rfind("savegame.", 0) == 0) {
            // At the root, or directly under the data folder, this is the
            // save folder (or its import staging) whatever follows it.
            if (depth == 0) {
                return true;
            }
            const std::string first = lower_relative.substr(0, lower_relative.find('/'));
            if (depth == 1 && first == "data") {
                return true;
            }
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
        depth++;
    }
    return false;
}

// The one installation path for every container: the same game validation,
// extraction and configuration, told what the files came from for its messages.
int install_source(Source& source, const fs::path& destination, const LauncherOptions& options,
    const char* kind)
{
    const std::string prefix = find_game_prefix(source.files);

    bool has_master = false;
    bool has_critter = false;
    bool has_patch = false;
    for (const SourceFile& file : source.files) {
        const std::string name = lower_ascii(file.name);
        if (name.size() < prefix.size() || name.compare(0, prefix.size(), lower_ascii(prefix)) != 0) {
            continue;
        }
        const std::string relative = name.substr(prefix.size());
        if (relative == "master.dat") {
            has_master = true;
        } else if (relative == "critter.dat") {
            has_critter = true;
        } else if (relative == "patch000.dat") {
            has_patch = true;
        }
    }

    const bool requires_patch = is_fallout2(options);
    const std::string from = std::string("This ") + kind + " doesn't look like a ";
    if (requires_patch && !has_patch) {
        fail(from + "Fallout 2 installation: patch000.dat not found. If this is the first game, choose Fallout in the launcher.");
        return LAUNCHER_ERROR;
    }
    if (!requires_patch && has_patch) {
        // patch000.dat only exists in Fallout 2. Extracting it over Fallout 1
        // mixes the two data sets and the engine crashes on the first map.
        fail(from + "Fallout installation: it contains patch000.dat. Choose Fallout 2 in the launcher first.");
        return LAUNCHER_ERROR;
    }
    if (!has_master || !has_critter) {
        std::string missing;
        if (!has_master) {
            missing = "master.dat";
        }
        if (!has_critter) {
            if (!missing.empty()) {
                missing += " and ";
            }
            missing += "critter.dat";
        }
        std::string message = from + game_name(options) + " installation: " + missing + " not found.";
        if (source.disc) {
            message += " If this is one disc of a set, import the disc that holds the game files.";
        }
        fail(message);
        return LAUNCHER_ERROR;
    }

    if (!has_data_folder(source.files, prefix)) {
        fail(from + game_name(options) + " installation: the data folder is missing.");
        return LAUNCHER_ERROR;
    }

    uint64_t total_bytes = 0;
    for (const SourceFile& file : source.files) {
        const std::string name = lower_ascii(file.name);
        if (name.size() < prefix.size() || name.compare(0, prefix.size(), lower_ascii(prefix)) != 0) {
            continue;
        }
        if (file.size > kMaxArchiveBytes - total_bytes) {
            fail("This installation holds too much data to unpack.");
            return LAUNCHER_ERROR;
        }
        total_bytes += file.size;
    }

    if (!check_install_root(destination)) {
        return LAUNCHER_ERROR;
    }
    if (!require_free_space(destination, total_bytes)) {
        return LAUNCHER_ERROR;
    }

    // Unpacking an archive has a progress of its own, so this phase starts over.
    g_progress_done.store(0);
    g_progress_total.store(std::max<uint64_t>(total_bytes, 1));

    // The new files are written into a journal folder of its own and swapped in
    // when they are complete, so a failed or interrupted import leaves the
    // installation the player has exactly as it was.
    InstallTransaction txn;
    if (!begin_transaction(destination, txn)) {
        return LAUNCHER_ERROR;
    }

    const fs::path staging = txn.staging;

    auto discard = [&txn]() {
        std::string cleanup_error;
        remove_transaction_dir(txn.dir, &cleanup_error, txn.token_path);
    };

    uint32_t extracted = 0;
    std::unordered_map<std::string, std::string> staged_names;
    std::unordered_set<std::string> staged_folders;
    for (const SourceFile& file : source.files) {
        const std::string name = lower_ascii(file.name);
        if (name.size() < prefix.size() || name.compare(0, prefix.size(), lower_ascii(prefix)) != 0) {
            continue;
        }

        const std::string relative = file.name.substr(prefix.size());
        if (relative.empty()) {
            continue;
        }

        // Savegames are the player's data, never installation data: ignore any
        // entry that would replace them, in either folder a game keeps them
        // in, as a file or as a folder, and anything that would plant a
        // journal or a reserved top-level name for the other game.
        const std::string lower_relative = lower_ascii(relative);
        const std::string top = lower_relative.substr(0, lower_relative.find('/'));
        if (is_save_adjacent(lower_relative) || is_reserved_name(top)) {
            continue;
        }

        // Two entries one filesystem would store as one file, or a file
        // where another entry needs a folder, must not overwrite each other
        // in extraction order.
        {
            const std::string key = collision_key(relative);
            if (staged_names.count(key) != 0 || staged_folders.count(key) != 0) {
                discard();
                fail("This archive holds two files with the same name ("
                    + quote(relative) + ").");
                return LAUNCHER_ERROR;
            }
            size_t slash = relative.find('/');
            bool folder_conflict = false;
            while (slash != std::string::npos) {
                const std::string folder_key = collision_key(relative.substr(0, slash));
                if (staged_names.count(folder_key) != 0) {
                    folder_conflict = true;
                    break;
                }
                staged_folders.insert(folder_key);
                slash = relative.find('/', slash + 1);
            }
            if (folder_conflict) {
                discard();
                fail("This archive holds a file and a folder with the same name ("
                    + quote(relative) + ").");
                return LAUNCHER_ERROR;
            }
            staged_names.emplace(key, relative);
        }

        set_status("Installing " + relative + "...");

        if (!read_source_file(source, file, staging / fs::path(relative), staging)) {
            discard();
            return LAUNCHER_ERROR;
        }

        extracted++;
    }

    source.archive.close();

    if (extracted == 0) {
        discard();
        fail(std::string("The ") + kind + " didn't contain any game files to install.");
        return LAUNCHER_ERROR;
    }

    set_status("Checking game data...");
    InstallLayout layout = detect_layout(staging);
    if (!layout_is_complete(layout, options.game)) {
        discard();
        fail("Some game files are missing after extraction: " + describe_missing(layout, options.game) + ".");
        return LAUNCHER_ERROR;
    }
    {
        std::string damaged;
        if (!layout_dat_files_plausible(staging, layout, options.game, &damaged)) {
            discard();
            fail("The game data in " + damaged
                + " is damaged or incomplete, so the previous installation was kept.");
            return LAUNCHER_ERROR;
        }
    }

    // The player's saves, the backups they made and the language packs they
    // installed are merged back from the old installation at the commit, rather
    // than carried here: the journal already holds the old copies.

    if (!ensure_save_directories(staging)) {
        discard();
        return LAUNCHER_ERROR;
    }

    set_status("Writing configuration...");
    if (!write_configs(staging, layout, options)) {
        discard();
        return LAUNCHER_ERROR;
    }

    // A Fallout 1 folder must not keep Fallout 2's patch archive from an
    // earlier import: the engine reads it as game data and crashes.
    if (!is_fallout2(options)) {
        std::error_code remove_ec;
        fs::remove(staging / "patch000.dat", remove_ec);
    }

    if (!prepare_entries(txn, options.game)) {
        discard();
        return LAUNCHER_ERROR;
    }

    set_status("Finishing installation...");
    if (commit_transaction(txn, options.game) != CommitResult::Ok) {
        return LAUNCHER_ERROR;
    }

    g_progress_done.store(g_progress_total.load());
    set_status("Game data installed.");
    return LAUNCHER_OK;
}

int install_from_image(const fs::path& image_path, const fs::path& destination,
    const LauncherOptions& options)
{
    set_status("Reading the disc image...");

    Source source;
    source.disc = true;

    std::string error;
    if (!launcher_disc_open(image_path.string().c_str(), &source.image, &source.disc_files, &error)) {
        fail(error.empty() ? "This disc image has no readable ISO 9660 filesystem." : error);
        return LAUNCHER_ERROR;
    }

    for (size_t index = 0; index < source.disc_files.size(); index++) {
        source.files.push_back({ source.disc_files[index].name, source.disc_files[index].size,
            nullptr, index });
    }

    return install_source(source, destination, options, "disc image");
}

// A ZIP of a CD holds the disc rather than the game's own files: the image and
// the CUE beside it are unpacked into a folder of the app's own, and the same
// disc reader installs from there.
int install_from_zip_image(const char* zip_path, const std::vector<ZipEntry>& entries,
    const ZipEntry& image, const fs::path& destination, const LauncherOptions& options)
{
    TempFolder temporary;
    if (!temporary.create()) {
        return LAUNCHER_ERROR;
    }

    std::ifstream archive(zip_path, std::ios::binary);
    if (!archive) {
        fail("Cannot open the game archive.");
        return LAUNCHER_ERROR;
    }

    const size_t slash = image.name.find_last_of('/');
    const std::string directory = slash == std::string::npos ? std::string() : image.name.substr(0, slash + 1);

    uint64_t total = 0;
    for (const ZipEntry& entry : entries) {
        const std::string relative = entry.name.compare(0, directory.size(), directory) == 0
            ? entry.name.substr(directory.size())
            : std::string();
        if (!relative.empty() && relative.find('/') == std::string::npos && is_image_name(relative)) {
            total += entry.uncompressed_size;
        }
    }
    g_progress_total.store(std::max<uint64_t>(total, 1));

    // The image and the installation unpacked from it are on the device at
    // the same time; the image's own size bounds both.
    if (!require_free_space(destination, total + total / 2)) {
        return LAUNCHER_ERROR;
    }

    for (const ZipEntry& entry : entries) {
        if (entry.name.compare(0, directory.size(), directory) != 0) {
            continue;
        }
        const std::string relative = entry.name.substr(directory.size());
        if (relative.empty() || relative.find('/') != std::string::npos || !is_image_name(relative)) {
            continue;
        }

        set_status("Unpacking " + relative + "...");
        if (!extract_entry(archive, entry, temporary.path / fs::path(relative),
                temporary.path)) {
            return LAUNCHER_ERROR;
        }
    }

    archive.close();

    return install_from_image(temporary.path / fs::path(image.name.substr(directory.size())),
        destination, options);
}

// Whether the name is the game's own master.dat, by its last path part.
bool is_master_dat_name(const std::string& name)
{
    const size_t slash = name.find_last_of('/');
    const std::string base = lower_ascii(slash == std::string::npos
            ? name
            : name.substr(slash + 1));
    return base == "master.dat";
}

bool has_master_dat_file(const std::vector<SourceFile>& files)
{
    for (const SourceFile& file : files) {
        if (is_master_dat_name(file.name)) {
            return true;
        }
    }
    return false;
}

// A container the importer can open inside another one.
bool is_container_name(const std::string& name)
{
    const std::string lower = lower_ascii(name);
    for (const char* extension : { ".zip", ".7z", ".rar" }) {
        const size_t length = std::strlen(extension);
        if (lower.size() > length && lower.compare(lower.size() - length, length, extension) == 0) {
            return true;
        }
    }
    return is_image_name(name);
}

// Whether a container inside an archive holds the selected game: master,
// critter and (for Fallout 2) patch archives under one prefix, with a data
// folder. Only such a container is opened first, so an archive that carries
// a disc image and a ZIP of something else installs the right one; the
// caller still tries the other candidates if this one fails to install.
bool names_hold_game(const std::vector<std::string>& names, const LauncherOptions& options)
{
    std::vector<SourceFile> files;
    for (const std::string& name : names) {
        files.push_back({ name, 0, nullptr, 0 });
    }
    const std::string prefix = find_game_prefix(files);
    bool master = false;
    bool critter = false;
    bool patch = false;
    for (const std::string& name : names) {
        const std::string lower = lower_ascii(name);
        if (lower.size() < prefix.size()
            || lower.compare(0, prefix.size(), lower_ascii(prefix)) != 0) {
            continue;
        }
        const std::string relative = lower.substr(prefix.size());
        master = master || relative == "master.dat";
        critter = critter || relative == "critter.dat";
        patch = patch || relative == "patch000.dat";
    }
    if (!master || !critter || !has_data_folder(files, prefix)) {
        return false;
    }
    return is_fallout2(options) ? patch : !patch;
}

bool nested_holds_game(const fs::path& path, const LauncherOptions& options)
{
    const Container container = detect_container(path.string().c_str());

    if (container == Container::Image) {
        LauncherDiscImage image;
        std::vector<LauncherDiscFile> files;
        std::string error;
        if (!launcher_disc_open(path.string().c_str(), &image, &files, &error)) {
            return false;
        }
        std::vector<std::string> names;
        for (const LauncherDiscFile& file : files) {
            names.push_back(file.name);
        }
        return names_hold_game(names, options);
    }

    if (container == Container::Archive) {
        std::vector<LauncherArchiveEntry> entries;
        std::string error;
        if (!launcher_archive_open(path.string().c_str(), &entries, &error)) {
            return false;
        }
        std::vector<std::string> names;
        for (const LauncherArchiveEntry& entry : entries) {
            names.push_back(entry.name);
        }
        return names_hold_game(names, options);
    }

    std::ifstream archive;
    std::vector<ZipEntry> entries;
    if (!load_archive(path.string().c_str(), archive, entries)) {
        return false;
    }
    std::vector<std::string> names;
    for (const ZipEntry& entry : entries) {
        names.push_back(entry.name);
    }
    archive.close();
    return names_hold_game(names, options);
}

// One container, opened by what it holds rather than by its name: a disc image, a
// 7z or RAR archive, or a ZIP of the game or of a disc. `depth` is how many
// containers deep the import already is.
int install_container(const char* path, const fs::path& destination,
    const LauncherOptions& options, int depth);

// A 7z or RAR archive is unpacked into a folder of the app's own, and the game
// is installed from there by the path every other container uses, so the same
// Fallout 1 and Fallout 2 checks see the same files.
int install_from_archive(const char* path, const fs::path& destination,
    const LauncherOptions& options, int depth)
{
    set_status("Reading the archive...");

    std::vector<LauncherArchiveEntry> entries;
    std::string error;
    if (!launcher_archive_open(path, &entries, &error)) {
        fail(error.empty() ? "This archive cannot be read." : error);
        return LAUNCHER_ERROR;
    }

    uint64_t total = 0;
    for (const LauncherArchiveEntry& entry : entries) {
        if (entry.size > kMaxArchiveBytes - total) {
            fail("This archive holds too much data to unpack.");
            return LAUNCHER_ERROR;
        }
        total += entry.size;
    }
    // The unpacked archive and the installation copied from it coexist.
    if (!require_free_space(destination, total + total / 2)) {
        return LAUNCHER_ERROR;
    }
    g_progress_done.store(0);
    g_progress_total.store(std::max<uint64_t>(total, 1));

    TempFolder temporary;
    if (!temporary.create()) {
        return LAUNCHER_ERROR;
    }

    set_status("Unpacking the archive...");
    if (!launcher_archive_extract(path, temporary.path.string().c_str(), add_progress, nullptr,
            &error)) {
        fail(error.empty() ? "This archive cannot be read." : error);
        return LAUNCHER_ERROR;
    }

    Source source;
    source.folder = temporary.path;

    std::error_code ec;
    fs::recursive_directory_iterator entry(temporary.path, ec);
    const fs::recursive_directory_iterator last;
    while (!ec && entry != last) {
        if (entry->is_regular_file(ec)) {
            const fs::path relative = entry->path().lexically_relative(temporary.path);
            const std::uintmax_t size = fs::file_size(entry->path(), ec);
            if (!ec && !relative.empty()) {
                source.files.push_back({ relative.generic_string(),
                    static_cast<uint64_t>(size), nullptr, 0 });
            }
        }
        entry.increment(ec);
    }

    if (ec) {
        fail("Cannot read the files unpacked from the archive.");
        return LAUNCHER_ERROR;
    }

    if (source.files.empty()) {
        fail("This archive holds no files the launcher can read.");
        return LAUNCHER_ERROR;
    }

    // An archive of a game CD or of a ZIP: the container inside it is opened the
    // way the container itself would be. Only a container that holds the game is
    // taken, so an archive with two of them installs the right one, and the
    // nesting stops at one level so a crafted archive cannot nest forever.
    if (depth < 3 && !has_master_dat_file(source.files)) {
        // Candidates that hold the selected game first, then the rest: the
        // first that installs wins, and a failure leaves the installation
        // untouched (the transaction rolls back), so trying the next is
        // safe. The first failure is the one reported if none installs.
        std::vector<fs::path> preferred;
        std::vector<fs::path> others;
        for (const SourceFile& file : source.files) {
            if (!is_container_name(file.name) || is_junk_entry(file.name)) {
                continue;
            }
            const fs::path nested = temporary.path / fs::path(file.name);
            if (nested_holds_game(nested, options)) {
                preferred.push_back(nested);
            } else {
                others.push_back(nested);
            }
        }
        std::string first_error;
        size_t tried = 0;
        for (const std::vector<fs::path>* group : { &preferred, &others }) {
            for (const fs::path& nested : *group) {
                if (tried >= 8) {
                    break;
                }
                tried++;
                set_status("Opening " + nested.filename().string() + "...");
                if (install_container(nested.string().c_str(), destination, options,
                        depth + 1) == LAUNCHER_OK) {
                    return LAUNCHER_OK;
                }
                if (first_error.empty()) {
                    first_error = last_error_text();
                }
            }
        }
        if (tried != 0) {
            fail(first_error.empty() ? "This archive holds no game the launcher can install."
                                     : first_error);
            return LAUNCHER_ERROR;
        }
    }

    return install_source(source, destination, options, "archive");
}

// One container, opened by what it holds rather than by its name: a disc image, a
// 7z or RAR archive, or a ZIP of the game or of a disc.
int install_container(const char* path, const fs::path& destination,
    const LauncherOptions& options, int depth)
{
    if (depth > 3) {
        fail("This archive nests containers too deeply.");
        return LAUNCHER_ERROR;
    }

    switch (detect_container(path)) {
    case Container::Image: {
        std::error_code ec;
        const uint64_t size = fs::file_size(fs::path(path), ec);
        if (!ec && !require_free_space(destination, size)) {
            return LAUNCHER_ERROR;
        }
        return install_from_image(fs::path(path), destination, options);
    }
    case Container::Archive:
        return install_from_archive(path, destination, options, depth);
    case Container::Zip:
        break;
    }

    std::ifstream archive;
    std::vector<ZipEntry> entries;
    if (!load_archive(path, archive, entries)) {
        return LAUNCHER_ERROR;
    }

    const std::vector<const ZipEntry*> images = find_game_images(entries);

    // A ZIP of the game's own files installs from them; one that only holds
    // a disc, or whose stray master.dat does not make a game, falls through
    // to the disc images inside it, each tried in turn.
    std::string first_error;
    if (zip_has_master_dat(entries)) {
        Source source;
        source.archive = std::move(archive);
        for (const ZipEntry& entry : entries) {
            source.files.push_back({ entry.name, entry.uncompressed_size, &entry, 0 });
        }
        if (install_source(source, destination, options, "archive") == LAUNCHER_OK) {
            return LAUNCHER_OK;
        }
        first_error = last_error_text();
        if (images.empty()) {
            return LAUNCHER_ERROR;
        }
    } else {
        archive.close();
    }

    for (const ZipEntry* image : images) {
        if (install_from_zip_image(path, entries, *image, destination, options)
            == LAUNCHER_OK) {
            return LAUNCHER_OK;
        }
        if (first_error.empty()) {
            first_error = last_error_text();
        }
    }

    if (!images.empty() || !first_error.empty()) {
        fail(first_error.empty() ? "This archive holds no game the launcher can install."
                                 : first_error);
        return LAUNCHER_ERROR;
    }

    // No master.dat and no disc image: let the ordinary path say what is
    // missing.
    std::ifstream reopened;
    std::vector<ZipEntry> reopened_entries;
    if (!load_archive(path, reopened, reopened_entries)) {
        return LAUNCHER_ERROR;
    }
    Source source;
    source.archive = std::move(reopened);
    for (const ZipEntry& entry : reopened_entries) {
        source.files.push_back({ entry.name, entry.uncompressed_size, &entry, 0 });
    }
    return install_source(source, destination, options, "archive");
}


// ---------------------------------------------------------------------------
// Save-import and language-pack recovery
//
// Both swaps are journalled in the folder they touch, under reserved names
// an archive cannot plant, and recovery runs at startup (through
// launcher_recover_install), before another import, and before a backup, so
// a stopped swap is finished or undone before anything reads the result.
// ---------------------------------------------------------------------------

bool remove_tree_if_plain(const fs::path& path)
{
    std::error_code ec;
    const fs::file_status status = fs::symlink_status(path, ec);
    if (ec) {
        return true; // already gone
    }
    if (fs::is_symlink(status)) {
        return fail(path.string() + " is a link and was left untouched.");
    }
    fs::remove_all(path, ec);
    if (ec) {
        return fail("Cannot remove " + path.string() + ": " + ec.message());
    }
    sync_directory(path.parent_path());
    return true;
}

bool recover_save_import(const fs::path& install_dir)
{
    const fs::path saves = savegame_root(install_dir);
    const fs::path parent = saves.parent_path();
    const fs::path journal = parent / ".vaultos-save-import";
    std::error_code ec;

    const fs::file_status journal_status = fs::symlink_status(journal, ec);
    if (!ec && fs::is_regular_file(journal_status) && !fs::is_symlink(journal_status)) {
        std::ifstream stream(journal.string());
        std::string marker;
        std::string state;
        std::string staging_name;
        std::string previous_name;
        std::string had_saves;
        if (!std::getline(stream, marker) || marker != "VaultOS save import"
            || !std::getline(stream, state)
            || !std::getline(stream, staging_name)
            || !std::getline(stream, previous_name)
            || !std::getline(stream, had_saves)
            || !is_plain_name(staging_name) || !is_plain_name(previous_name)
            || staging_name.rfind("SAVEGAME.importing", 0) != 0
            || previous_name.rfind("SAVEGAME.previous", 0) != 0) {
            return fail("The save-import journal in " + parent.string()
                + " cannot be read, so the saves were left untouched.");
        }
        const fs::path staging = parent / staging_name;
        const fs::path previous = parent / previous_name;

        if (state == "prepared") {
            // The swap never started: the old saves are where they were.
            if (!fs::exists(saves, ec) && fs::is_directory(previous, ec)) {
                ec.clear();
                fs::rename(previous, saves, ec);
                if (ec) {
                    return fail("Cannot restore " + previous.string() + ": " + ec.message());
                }
                sync_directory(parent);
            }
            ec.clear();
            if (!remove_tree_if_plain(staging)) {
                return false;
            }
            return remove_tree_if_plain(journal);
        }
        if (state == "committed") {
            if (!remove_tree_if_plain(previous) || !remove_tree_if_plain(staging)) {
                return false;
            }
            return remove_tree_if_plain(journal);
        }
        if (state != "swapping") {
            return fail("The save-import journal in " + parent.string()
                + " carries a state this launcher does not know. The saves were left untouched.");
        }
        // Mid-swap: the previous saves win, wherever the new ones got to.
        ec.clear();
        if (fs::is_directory(previous, ec) && !fs::is_symlink(fs::symlink_status(previous, ec))) {
            ec.clear();
            if (!remove_tree_if_plain(saves)) {
                return false;
            }
            fs::rename(previous, saves, ec);
            if (ec) {
                return fail("Cannot restore " + previous.string() + ": " + ec.message()
                    + " The saves are kept there.");
            }
            sync_directory(parent);
        } else if (had_saves == "0") {
            ec.clear();
            if (!remove_tree_if_plain(saves)) {
                return false;
            }
        } else {
            ec.clear();
            if (!fs::is_directory(saves, ec)) {
                return fail("The saved games could not be found after an interrupted "
                    "import. Nothing was changed; the journal is kept at "
                    + journal.string() + ".");
            }
            ec.clear();
        }
        if (!remove_tree_if_plain(staging)) {
            return false;
        }
        return remove_tree_if_plain(journal);
    }
    ec.clear();

    // No journal: a swap from before journalling, or none at all. The
    // previous folder is the only copy whenever the active folder is
    // missing or holds no readable save, and is never deleted in that state.
    const fs::path previous = parent / "SAVEGAME.previous";
    const fs::path importing = parent / "SAVEGAME.importing";

    std::vector<fs::path> stale_importing;
    std::vector<fs::path> stale_previous;
    fs::directory_iterator scan(parent, ec);
    const fs::directory_iterator last;
    while (!ec && scan != last) {
        const fs::path path = scan->path();
        scan.increment(ec);
        const std::string name = path.filename().string();
        std::error_code type_ec;
        const fs::file_status status = fs::symlink_status(path, type_ec);
        if (type_ec || fs::is_symlink(status) || !fs::is_directory(status)) {
            continue;
        }
        if (name.rfind("SAVEGAME.importing-", 0) == 0) {
            stale_importing.push_back(path);
        } else if (name.rfind("SAVEGAME.previous-", 0) == 0) {
            stale_previous.push_back(path);
        }
    }
    ec.clear();

    const bool saves_is_dir = fs::is_directory(saves, ec)
        && !fs::is_symlink(fs::symlink_status(saves, ec));
    ec.clear();
    const bool saves_plausible = saves_is_dir && folder_has_plausible_save(saves);

    auto restore_from = [&saves, &parent](const fs::path& source) {
        std::error_code rename_ec;
        if (fs::exists(saves, rename_ec)) {
            const fs::path empty = parent / (".vaultos-empty-" + random_suffix());
            fs::rename(saves, empty, rename_ec);
            if (rename_ec) {
                return fail("Cannot restore " + source.string() + ": " + rename_ec.message());
            }
            fs::rename(source, saves, rename_ec);
            if (rename_ec) {
                std::error_code back_ec;
                fs::rename(empty, saves, back_ec);
                return fail("Cannot restore " + source.string() + ": " + rename_ec.message());
            }
            std::error_code remove_ec;
            fs::remove_all(empty, remove_ec);
        } else {
            rename_ec.clear();
            fs::rename(source, saves, rename_ec);
            if (rename_ec) {
                return fail("Cannot restore " + source.string() + ": " + rename_ec.message());
            }
        }
        sync_directory(parent);
        return true;
    };

    if (!saves_plausible) {
        // Prefer the previous saves, then a staged import, then any stale
        // previous folder: whichever holds a readable save is restored.
        std::vector<fs::path> candidates = { previous, importing };
        candidates.insert(candidates.end(), stale_previous.begin(), stale_previous.end());
        candidates.insert(candidates.end(), stale_importing.begin(), stale_importing.end());
        for (const fs::path& candidate : candidates) {
            ec.clear();
            if (fs::is_directory(candidate, ec)
                && !fs::is_symlink(fs::symlink_status(candidate, ec))
                && folder_has_plausible_save(candidate)) {
                ec.clear();
                const fs::file_status saves_status = fs::symlink_status(saves, ec);
                if (!ec && !saves_is_dir) {
                    return fail("Cannot restore the saved games: a file is where "
                        + saves.string() + " belongs. The saves are kept at "
                        + candidate.string() + ".");
                }
                ec.clear();
                if (!restore_from(candidate)) {
                    return false;
                }
                break;
            }
        }
        ec.clear();
        if (!fs::exists(saves, ec) && fs::is_directory(previous, ec)) {
            // Even without a readable save in it, the previous folder is
            // the only copy there is; put it back rather than lose it.
            ec.clear();
            if (!restore_from(previous)) {
                return false;
            }
        }
        ec.clear();
    }

    // Whatever is left beside a save folder that holds readable saves is
    // staging from a finished or abandoned import.
    ec.clear();
    if (fs::is_directory(saves, ec) && folder_has_plausible_save(saves)) {
        ec.clear();
        for (const fs::path& stale : { previous, importing }) {
            if (!remove_tree_if_plain(stale)) {
                return false;
            }
        }
        for (const fs::path& stale : stale_importing) {
            if (!remove_tree_if_plain(stale)) {
                return false;
            }
        }
        for (const fs::path& stale : stale_previous) {
            if (!remove_tree_if_plain(stale)) {
                return false;
            }
        }
    }
    return true;
}

struct LanguageSwap {
    std::string language; // canonical folder name
    std::string old_name; // spelling already there, empty when none
};

bool recover_language_packs(const fs::path& install_dir)
{
    const InstallLayout layout = detect_layout(install_dir);
    const fs::path data = install_dir
        / (layout.data_folder.empty() ? std::string("data") : layout.data_folder);
    std::error_code ec;
    if (!fs::is_directory(data, ec)) {
        return true;
    }
    ec.clear();

    std::vector<fs::path> staging_dirs;
    fs::directory_iterator scan(data, ec);
    const fs::directory_iterator last;
    while (!ec && scan != last) {
        const fs::path path = scan->path();
        scan.increment(ec);
        if (path.filename().string().rfind(".vaultos-lang-", 0) != 0) {
            continue;
        }
        std::error_code type_ec;
        const fs::file_status status = fs::symlink_status(path, type_ec);
        if (!type_ec && fs::is_directory(status) && !fs::is_symlink(status)) {
            staging_dirs.push_back(path);
        }
    }
    ec.clear();

    for (const fs::path& staging : staging_dirs) {
        std::ifstream marker((staging / "marker").string());
        std::string marker_line;
        if (!std::getline(marker, marker_line) || marker_line != "VaultOS language pack") {
            continue; // not ours to remove
        }
        std::string state;
        std::vector<std::string> started;
        {
            std::ifstream stream((staging / "state").string());
            std::getline(stream, state);
            std::string line;
            while (std::getline(stream, line)) {
                if (!line.empty()) {
                    started.push_back(line);
                }
            }
        }
        std::string text_name = "text";
        std::vector<LanguageSwap> swaps;
        {
            std::ifstream stream((staging / "entries").string());
            std::string line;
            while (std::getline(stream, line)) {
                std::istringstream reader(line);
                std::string kind;
                std::string first;
                std::string second;
                if (!(reader >> kind >> std::quoted(first))) {
                    continue;
                }
                if (kind == "text") {
                    text_name = first;
                } else if (kind == "language" && (reader >> std::quoted(second))) {
                    swaps.push_back({ first, second });
                }
            }
        }
        if (!is_plain_name(text_name)) {
            return fail("The language-pack journal in " + staging.string()
                + " cannot be read, so it was left untouched.");
        }

        if (state != "committed") {
            // Roll back every language whose swap had started.
            for (const LanguageSwap& swap : swaps) {
                if (std::find(started.begin(), started.end(), swap.language)
                    == started.end()) {
                    continue;
                }
                if (!is_plain_name(swap.language)
                    || (!swap.old_name.empty() && !is_plain_name(swap.old_name))) {
                    return fail("The language-pack journal in " + staging.string()
                        + " cannot be read, so it was left untouched.");
                }
                const fs::path backup = staging / ("backup-" + swap.language);
                const fs::path target = data / text_name / swap.language;
                ec.clear();
                if (fs::is_directory(backup, ec)) {
                    ec.clear();
                    if (!remove_tree_if_plain(target)) {
                        return false;
                    }
                    const fs::path restore = data / text_name
                        / (swap.old_name.empty() ? swap.language : swap.old_name);
                    if (restore != target && !remove_tree_if_plain(restore)) {
                        return false;
                    }
                    fs::rename(backup, restore, ec);
                    if (ec) {
                        return fail("Cannot restore " + backup.string() + ": "
                            + ec.message() + " The previous language files are kept there.");
                    }
                    sync_directory(data / text_name);
                } else if (swap.old_name.empty()) {
                    ec.clear();
                    if (!remove_tree_if_plain(target)) {
                        return false;
                    }
                }
                ec.clear();
            }
        }
        if (!remove_tree_if_plain(staging)) {
            return false;
        }
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// C API
// ---------------------------------------------------------------------------

static void launcher_default_options_impl(LauncherOptions* options)
{
    if (options == NULL) {
        return;
    }

    std::memset(options, 0, sizeof(*options));
    options->width = 1280;
    options->height = 720;
    options->sound = 1;
    options->music = 1;
    options->speech = 1;
    options->master_volume = 70;
    options->music_volume = 70;
    options->sfx_volume = 70;
    options->speech_volume = 70;
    options->language = LAUNCHER_LANGUAGE_ENGLISH;
    options->game = LAUNCHER_GAME_FALLOUT1;
    options->target_highlight = 1;
    options->game_difficulty = 1;
    options->combat_difficulty = 1;
}

static void launcher_scan_impl(const char* install_dir, int32_t game, LauncherInstallInfo* info)
{
    if (info == NULL) {
        return;
    }

    std::memset(info, 0, sizeof(*info));

    if (install_dir == NULL || install_dir[0] == '\0') {
        return;
    }

    InstallLayout layout;
    get_install_info(fs::path(install_dir), game, *info, layout);
}

static int32_t launcher_save_slot_kind_impl(int32_t slot)
{
    switch (slot) {
    case 1:
        return LAUNCHER_SAVE_QUICK;
    case 2:
        return LAUNCHER_SAVE_AUTO;
    case 3:
        return LAUNCHER_SAVE_BACKGROUND;
    default:
        return LAUNCHER_SAVE_MANUAL;
    }
}

static int32_t launcher_save_kind_impl(const char* name)
{
    if (name == NULL || name[0] == '\0') {
        return LAUNCHER_SAVE_MANUAL;
    }

    // An older build's quick save could land in any slot, so the name it carries
    // says what it is even when the slot does not.
    const std::string value = lower_ascii(name);
    if (value == "quick save") {
        return LAUNCHER_SAVE_QUICK;
    }
    if (value == "auto save") {
        return LAUNCHER_SAVE_AUTO;
    }
    if (value == "background save" || value == "guard save") {
        return LAUNCHER_SAVE_BACKGROUND;
    }
    return LAUNCHER_SAVE_MANUAL;
}

static int launcher_recover_install_impl(const char* install_dir)
{
    clear_messages();

    if (install_dir == NULL || install_dir[0] == '\0') {
        fail("No install folder was provided.");
        return LAUNCHER_ERROR;
    }

    const fs::path destination(install_dir);
    if (!check_install_root(destination)) {
        return LAUNCHER_ERROR;
    }
    cleanup_stale_temp_folders();
    // The install journal, a stopped language-pack swap and a stopped
    // save import are all finished or rolled back here, before the
    // launcher reads saves or languages.
    if (!recover_install(destination)
        || !recover_language_packs(destination)
        || !recover_save_import(destination)) {
        return LAUNCHER_ERROR;
    }

    return LAUNCHER_OK;
}

static int launcher_install_zip_impl(const char* zip_path, const char* install_dir, const LauncherOptions* options)
{
    LauncherOptions defaults;
    if (options == NULL) {
        launcher_default_options(&defaults);
        options = &defaults;
    }

    clear_messages();
    g_progress_done.store(0);
    g_progress_total.store(0);
    set_status("Opening game archive...");

    if (zip_path == NULL || zip_path[0] == '\0') {
        fail("No game archive was selected.");
        return LAUNCHER_ERROR;
    }
    if (install_dir == NULL || install_dir[0] == '\0') {
        fail("No install folder was provided.");
        return LAUNCHER_ERROR;
    }

    if (options->game != LAUNCHER_GAME_FALLOUT1
        && options->game != LAUNCHER_GAME_FALLOUT2) {
        fail("No game was selected.");
        return LAUNCHER_ERROR;
    }

    fs::path destination(install_dir);
    if (!check_install_root(destination)) {
        return LAUNCHER_ERROR;
    }
    std::error_code ec;
    fs::create_directories(destination, ec);
    if (ec) {
        fail("Cannot create the install folder: " + ec.message());
        return LAUNCHER_ERROR;
    }
    if (!fs::is_directory(destination, ec) || ec) {
        fail("Cannot create the install folder.");
        return LAUNCHER_ERROR;
    }
    cleanup_stale_temp_folders();

    if (!reject_installer(zip_path)) {
        return LAUNCHER_ERROR;
    }

    return install_container(zip_path, destination, *options, 0);
}

// ---------------------------------------------------------------------------
// Language packs
// ---------------------------------------------------------------------------

// Finds the shallowest `<folder>` tree in the archive - `text/` for a language
// pack, `savegame/` for a backup - so a pack wrapped in a folder, or holding a
// whole data folder, is still found.
static std::string find_tree_prefix(const std::vector<ZipEntry>& entries, const char* folder, bool& found)
{
    const std::string wanted = lower_ascii(folder);
    std::string best;
    found = false;

    for (const ZipEntry& entry : entries) {
        const std::string lower = lower_ascii(entry.name);
        size_t position = lower.find(wanted);
        while (position != std::string::npos) {
            // Only the folder at the start of a path counts, not `art/text/`.
            if (position == 0 || lower[position - 1] == '/') {
                std::string prefix = entry.name.substr(0, position);
                if (!found || prefix.size() < best.size()) {
                    best = prefix;
                    found = true;
                }
                break;
            }
            position = lower.find(wanted, position + 1);
        }
    }

    return best;
}

// A pack's language folder under whichever name its edition used. The engine asks
// for `text/<language>` with the English name, so a pack shipped as text/FRANCAIS
// or text/DEUTSCH is stored under the name it looks for.
struct LanguageFolder {
    const char* folder;
    const char* canonical;
    int32_t bit;
};

const LanguageFolder kLanguageFolders[] = {
    { "english", "english", 1 << LAUNCHER_LANGUAGE_ENGLISH },
    { "englisch", "english", 1 << LAUNCHER_LANGUAGE_ENGLISH },
    { "anglais", "english", 1 << LAUNCHER_LANGUAGE_ENGLISH },
    { "french", "french", 1 << LAUNCHER_LANGUAGE_FRENCH },
    { "francais", "french", 1 << LAUNCHER_LANGUAGE_FRENCH },
    { "german", "german", 1 << LAUNCHER_LANGUAGE_GERMAN },
    { "deutsch", "german", 1 << LAUNCHER_LANGUAGE_GERMAN },
    { "italian", "italian", 1 << LAUNCHER_LANGUAGE_ITALIAN },
    { "italiano", "italian", 1 << LAUNCHER_LANGUAGE_ITALIAN },
    { "spanish", "spanish", 1 << LAUNCHER_LANGUAGE_SPANISH },
    { "espanol", "spanish", 1 << LAUNCHER_LANGUAGE_SPANISH },
};

// Rewrites the `text/<language>/` head of a pack entry to the name the engine
// looks for, and records the language the entry belongs to.
static std::string canonical_text_path(const std::string& relative, int32_t& languages)
{
    const size_t start = sizeof("text/") - 1;
    const size_t slash = relative.find('/', start);
    if (slash == std::string::npos) {
        return relative;
    }

    const std::string folder = lower_ascii(relative.substr(start, slash - start));
    for (const LanguageFolder& known : kLanguageFolders) {
        if (folder == known.folder) {
            languages |= known.bit;
            return std::string("text/") + known.canonical + relative.substr(slash);
        }
    }

    return relative;
}

static int canonical_language_index(const std::string& canonical)
{
    if (canonical == "english") {
        return LAUNCHER_LANGUAGE_ENGLISH;
    }
    if (canonical == "french") {
        return LAUNCHER_LANGUAGE_FRENCH;
    }
    if (canonical == "german") {
        return LAUNCHER_LANGUAGE_GERMAN;
    }
    if (canonical == "italian") {
        return LAUNCHER_LANGUAGE_ITALIAN;
    }
    if (canonical == "spanish") {
        return LAUNCHER_LANGUAGE_SPANISH;
    }

    return -1;
}

static int launcher_install_language_pack_impl(const char* zip_path, const char* install_dir, int32_t* out_languages)
{
    clear_messages();
    g_progress_done.store(0);
    g_progress_total.store(0);
    set_status("Opening language pack...");

    if (out_languages != NULL) {
        *out_languages = 0;
    }

    if (zip_path == NULL || zip_path[0] == '\0') {
        fail("No language pack was selected.");
        return LAUNCHER_ERROR;
    }

    if (install_dir == NULL || install_dir[0] == '\0') {
        fail("No install folder was provided.");
        return LAUNCHER_ERROR;
    }
    if (!check_install_root(fs::path(install_dir))) {
        return LAUNCHER_ERROR;
    }
    if (!recover_language_packs(fs::path(install_dir))) {
        return LAUNCHER_ERROR;
    }

    std::ifstream archive;
    std::vector<ZipEntry> entries;
    if (!load_archive(zip_path, archive, entries)) {
        return LAUNCHER_ERROR;
    }

    // A game ZIP is not a translation: picking one here used to write its text
    // tree over the other game's data, so refuse it before extracting.
    for (const ZipEntry& entry : entries) {
        const std::string name = lower_ascii(entry.name);
        const std::string base = name.substr(name.find_last_of('/') + 1);
        if (base == "master.dat" || base == "critter.dat" || base == "patch000.dat") {
            fail("That is a game archive, not a language pack. Use IMPORT GAME on HOME for it.");
            return LAUNCHER_ERROR;
        }
    }

    bool found = false;
    const std::string prefix = find_tree_prefix(entries, "text/", found);
    if (!found) {
        fail("This archive has no text folder. A language pack is the game's own data/text folder, archived.");
        return LAUNCHER_ERROR;
    }

    struct PackFile {
        const ZipEntry* entry;
        std::string relative; // starts with "text/<canonical language>/"
        std::string language;
    };

    std::vector<PackFile> files;
    int32_t languages = 0;
    uint64_t total_bytes = 0;
    std::unordered_map<std::string, std::string> seen;
    std::unordered_set<std::string> language_folders;
    bool saw_unknown_language = false;

    for (const ZipEntry& entry : entries) {
        if (lower_ascii(entry.name).compare(0, prefix.size(), lower_ascii(prefix)) != 0) {
            continue;
        }

        const std::string relative = entry.name.substr(prefix.size());
        if (lower_ascii(relative).rfind("text/", 0) != 0) {
            continue;
        }

        int32_t file_languages = 0;
        const std::string canonical = canonical_text_path(relative, file_languages);
        if (file_languages == 0) {
            // An unknown language folder, or a file directly under text/:
            // never installed, and a pack of only those is refused below
            // before anything is written.
            saw_unknown_language = true;
            continue;
        }
        languages |= file_languages;

        const size_t start = sizeof("text/") - 1;
        const size_t slash = canonical.find('/', start);
        if (slash == std::string::npos) {
            continue;
        }
        const std::string language = canonical.substr(start, slash - start);
        language_folders.insert(language);

        const std::string key = collision_key(canonical);
        if (seen.count(key) != 0) {
            fail("This language pack holds two files with the same name ("
                + quote(canonical) + ").");
            return LAUNCHER_ERROR;
        }
        seen.emplace(key, canonical);

        if (entry.uncompressed_size > kMaxArchiveBytes - total_bytes) {
            fail("This language pack holds too much data to unpack.");
            return LAUNCHER_ERROR;
        }
        files.push_back({ &entry, canonical, language });
        total_bytes += entry.uncompressed_size;
    }

    if (files.empty() || languages == 0) {
        fail(saw_unknown_language
            ? "This pack holds no language the game can use. Its folders must be "
              "named for a language, such as text/english or text/french."
            : "This archive has no text folder. A language pack is the game's own data/text folder, archived.");
        return LAUNCHER_ERROR;
    }

    // A real pack carries message files; a folder of unrelated files under a
    // language name is not one.
    bool has_message_file = false;
    for (const PackFile& file : files) {
        const std::string lower = lower_ascii(file.relative);
        if (lower.size() > 4 && (lower.compare(lower.size() - 4, 4, ".msg") == 0
                || lower.compare(lower.size() - 4, 4, ".txt") == 0)
            && file.entry->uncompressed_size > 0) {
            has_message_file = true;
            break;
        }
    }
    if (!has_message_file) {
        fail("This pack holds no language files the game can read.");
        return LAUNCHER_ERROR;
    }

    const InstallLayout layout = detect_layout(install_dir);
    const fs::path data = fs::path(install_dir)
        / (layout.data_folder.empty() ? std::string("data") : layout.data_folder);
    std::error_code ec;
    const fs::file_status data_status = fs::symlink_status(data, ec);
    if (!ec && (fs::is_symlink(data_status) || !fs::is_directory(data_status))) {
        fail("Cannot use " + data.string() + ": it is not a folder.");
        return LAUNCHER_ERROR;
    }
    ec.clear();
    fs::create_directories(data, ec);
    if (ec) {
        fail("Cannot create " + data.string() + ": " + ec.message());
        return LAUNCHER_ERROR;
    }
    if (!require_free_space(data, total_bytes)) {
        return LAUNCHER_ERROR;
    }

    // The pack is unpacked into a staging folder of its own and swapped in
    // language by language under a journal, so a damaged or interrupted
    // pack leaves the installed text exactly as it was.
    const fs::path staging = data / (".vaultos-lang-" + random_suffix());
    if (!fs::create_directory(staging, ec) || ec) {
        fail("Cannot create " + staging.string() + ".");
        return LAUNCHER_ERROR;
    }
    auto discard = [&staging]() {
        std::string cleanup_error;
        remove_tree_if_plain(staging);
        (void)cleanup_error;
    };
    if (!write_text_file(staging / "marker", "VaultOS language pack\n")) {
        discard();
        return LAUNCHER_ERROR;
    }

    g_progress_total.store(std::max<uint64_t>(total_bytes, 1));
    set_status("Adding language files...");

    for (const PackFile& file : files) {
        if (!extract_entry(archive, *file.entry, staging / fs::path(file.relative),
                staging)) {
            discard();
            return LAUNCHER_ERROR;
        }
    }
    archive.close();
    sync_directory_tree(staging);

    // The text folder's existing spelling, and each language's, so the swap
    // replaces the folder the engine reads rather than a second spelling.
    std::string text_name = find_child(data, "text", true);
    if (!text_name.empty()) {
        ec.clear();
        const fs::file_status text_status = fs::symlink_status(data / text_name, ec);
        if (ec || fs::is_symlink(text_status) || !fs::is_directory(text_status)) {
            discard();
            fail("Cannot use " + (data / text_name).string() + ": it is not a folder.");
            return LAUNCHER_ERROR;
        }
        ec.clear();
    }
    if (text_name.empty()) {
        const fs::file_status text_status = fs::symlink_status(data / "text", ec);
        if (!ec && (fs::is_symlink(text_status) || !fs::is_directory(text_status))) {
            discard();
            fail("Cannot use " + (data / "text").string() + ": it is not a folder.");
            return LAUNCHER_ERROR;
        }
        ec.clear();
        text_name = "text";
        fs::create_directory(data / text_name, ec);
        if (ec) {
            discard();
            fail("Cannot create " + (data / text_name).string() + ": " + ec.message());
            return LAUNCHER_ERROR;
        }
    }

    std::vector<LanguageSwap> swaps;
    for (const std::string& language : language_folders) {
        std::string old_name = find_child(data / text_name, language, true);
        if (!old_name.empty()) {
            ec.clear();
            const fs::file_status old_status =
                fs::symlink_status(data / text_name / old_name, ec);
            if (ec || fs::is_symlink(old_status) || !fs::is_directory(old_status)) {
                discard();
                fail("Cannot replace " + (data / text_name / old_name).string()
                    + ": it is not a folder.");
                return LAUNCHER_ERROR;
            }
            ec.clear();
        }
        if (old_name.empty()) {
            ec.clear();
            const fs::file_status old_status =
                fs::symlink_status(data / text_name / language, ec);
            if (!ec && (fs::is_symlink(old_status) || !fs::is_directory(old_status))) {
                discard();
                fail("Cannot replace " + (data / text_name / language).string()
                    + ": a file is where the language folder belongs.");
                return LAUNCHER_ERROR;
            }
            ec.clear();
        }
        swaps.push_back({ language, old_name });
    }
    std::sort(swaps.begin(), swaps.end(),
        [](const LanguageSwap& left, const LanguageSwap& right) {
            return left.language < right.language;
        });

    {
        std::ostringstream journal;
        journal << "text " << std::quoted(text_name) << "\n";
        for (const LanguageSwap& swap : swaps) {
            journal << "language " << std::quoted(swap.language) << " "
                    << std::quoted(swap.old_name) << "\n";
        }
        if (!write_text_file(staging / "entries", journal.str())
            || !write_text_file(staging / "state", "prepared\n")) {
            discard();
            return LAUNCHER_ERROR;
        }
    }
    sync_directory(staging);
    sync_directory(data);

    std::vector<std::string> started;
    auto write_state = [&staging, &started](const char* state) {
        std::string text = std::string(state) + "\n";
        for (const std::string& language : started) {
            text += language + "\n";
        }
        return write_text_file(staging / "state", text);
    };
    auto rollback = [&staging, &data, &text_name, &swaps, &started]() {
        for (const LanguageSwap& swap : swaps) {
            if (std::find(started.begin(), started.end(), swap.language) == started.end()) {
                continue;
            }
            const fs::path backup = staging / ("backup-" + swap.language);
            const fs::path target = data / text_name / swap.language;
            std::error_code rollback_ec;
            if (fs::is_directory(backup, rollback_ec)) {
                rollback_ec.clear();
                remove_tree_if_plain(target);
                const fs::path restore = data / text_name
                    / (swap.old_name.empty() ? swap.language : swap.old_name);
                if (restore != target) {
                    remove_tree_if_plain(restore);
                }
                fs::rename(backup, restore, rollback_ec);
            } else if (swap.old_name.empty()) {
                remove_tree_if_plain(target);
            }
        }
    };

    for (const LanguageSwap& swap : swaps) {
        started.push_back(swap.language);
        if (!write_state("swapping")) {
            rollback();
            discard();
            return LAUNCHER_ERROR;
        }
        sync_directory(staging);

        const fs::path target = data / text_name / swap.language;
        if (!swap.old_name.empty()) {
            const fs::path old_path = data / text_name / swap.old_name;
            ec.clear();
            fs::rename(old_path, staging / ("backup-" + swap.language), ec);
            if (ec) {
                fail("Cannot replace the " + swap.language + " language files: "
                    + ec.message());
                rollback();
                discard();
                return LAUNCHER_ERROR;
            }
            sync_directory(data / text_name);
            sync_directory(staging);
        }
        ec.clear();
        fs::rename(staging / "text" / swap.language, target, ec);
        if (ec) {
            fail("Cannot install the " + swap.language + " language files: "
                + ec.message());
            rollback();
            discard();
            return LAUNCHER_ERROR;
        }
        sync_directory(data / text_name);
    }

    if (!write_state("committed")) {
        rollback();
        discard();
        return LAUNCHER_ERROR;
    }
    sync_directory(staging);
    discard();

    for (int index = 0; index <= LAUNCHER_LANGUAGE_SPANISH; index++) {
        g_pack_bytes[index].store(0);
    }
    int64_t largest = 0;
    for (const PackFile& file : files) {
        const int index = canonical_language_index(file.language);
        if (index < 0) {
            continue;
        }
        const int64_t bytes = g_pack_bytes[index].fetch_add(
            static_cast<int64_t>(file.entry->uncompressed_size))
            + static_cast<int64_t>(file.entry->uncompressed_size);
        largest = std::max(largest, bytes);
    }
    g_pack_largest.store(largest);

    if (out_languages != NULL) {
        *out_languages = languages;
    }

    g_progress_done.store(g_progress_total.load());
    set_status("Language files added.");
    return LAUNCHER_OK;
}

// ---------------------------------------------------------------------------
// Savegame backups
// ---------------------------------------------------------------------------

static bool write_u16(FILE* out, uint16_t value)
{
    const unsigned char bytes[2] = {
        static_cast<unsigned char>(value & 0xff),
        static_cast<unsigned char>((value >> 8) & 0xff),
    };
    return std::fwrite(bytes, 1, sizeof(bytes), out) == sizeof(bytes);
}

static bool write_u32(FILE* out, uint32_t value)
{
    const unsigned char bytes[4] = {
        static_cast<unsigned char>(value & 0xff),
        static_cast<unsigned char>((value >> 8) & 0xff),
        static_cast<unsigned char>((value >> 16) & 0xff),
        static_cast<unsigned char>((value >> 24) & 0xff),
    };
    return std::fwrite(bytes, 1, sizeof(bytes), out) == sizeof(bytes);
}

// day-month-(time)-fo(1/2)-bkup-(year)-#(number): the newest backup sorts by
// name, and no two backups ever share one.
static std::string backup_name(int game, int64_t number)
{
    const std::time_t now = std::time(nullptr);
    std::tm parts = {};
#if defined(_WIN32)
    localtime_s(&parts, &now);
#else
    localtime_r(&now, &parts);
#endif

    char name[64];
    if (std::snprintf(name, sizeof(name), "%02d-%02d-%02d%02d-%s-bkup-%04d-#%lld",
            parts.tm_mday,
            parts.tm_mon + 1,
            parts.tm_hour,
            parts.tm_min,
            game == LAUNCHER_GAME_FALLOUT2 ? "fo2" : "fo1",
            parts.tm_year + 1900,
            static_cast<long long>(number)) <= 0) {
        return "saves";
    }
    return name;
}

// One past the highest number in the folder, so a backup that is already there
// is never replaced by a new one. A crafted name with an enormous number is
// ignored past a cap rather than overflowing the counter.
static int64_t next_backup_number(const fs::path& folder)
{
    const int64_t cap = 999999999;
    int64_t highest = 0;

    std::error_code ec;
    fs::directory_iterator it(folder, ec);
    const fs::directory_iterator end;
    while (!ec && it != end) {
        const std::string name = it->path().filename().string();
        it.increment(ec);
        const size_t marker = name.rfind("-#");
        if (marker == std::string::npos) {
            continue;
        }
        int64_t number = 0;
        bool any = false;
        bool over_cap = false;
        for (size_t index = marker + 2; index < name.size()
             && name[index] >= '0' && name[index] <= '9'; index++) {
            any = true;
            number = number * 10 + (name[index] - '0');
            if (number > cap) {
                over_cap = true; // a crafted name, not a backup number
                break;
            }
        }
        if (over_cap) {
            continue;
        }
        if (any && number > highest) {
            highest = number;
        }
    }

    return highest >= cap ? -1 : highest + 1;
}

struct BackupFile {
    std::string name; // relative to the SAVEGAME folder
    uint64_t size = 0;
};

// Every file under a SAVEGAME folder, with the limits a ZIP32 backup can
// hold checked before anything is written. A link or special file is
// refused rather than silently left out of a backup that claims to hold
// the saves.
static bool savegame_files(const fs::path& root, std::vector<BackupFile>& files)
{
    std::error_code ec;
    const fs::file_status root_status = fs::symlink_status(root, ec);
    if (ec || fs::is_symlink(root_status) || !fs::is_directory(root_status)) {
        return true; // nothing to back up; the caller says so
    }

    std::unordered_map<std::string, std::string> seen;
    uint64_t total = 0;
    fs::recursive_directory_iterator it(root, ec);
    const fs::recursive_directory_iterator end;
    while (!ec && it != end) {
        const fs::path path = it->path();
        const int depth = it.depth();
        it.increment(ec);
        if (depth > 16) {
            return fail("The saved games nest too deeply to back up.");
        }
        std::error_code type_ec;
        const fs::file_status status = fs::symlink_status(path, type_ec);
        if (type_ec) {
            return fail("Cannot read " + path.string() + ".");
        }
        if (fs::is_directory(status) && !fs::is_symlink(status)) {
            continue;
        }
        if (fs::is_symlink(status) || !fs::is_regular_file(status)) {
            return fail("Cannot back up " + path.filename().string()
                + ": it is not a regular file. Remove it and try again.");
        }
        const std::string name = path.lexically_relative(root).generic_string();
        if (name.empty() || name.size() > 1000) {
            return fail("A saved-game file name is too long to back up.");
        }
        for (unsigned char character : name) {
            if (character < 0x20 || character == 0x7F) {
                return fail("A saved-game file name cannot be stored in a backup.");
            }
        }
        if (seen.count(collision_key(name)) != 0) {
            return fail("Two saved-game files have the same name (" + quote(name) + ").");
        }
        seen.emplace(collision_key(name), name);

        const uint64_t size = fs::file_size(path, type_ec);
        if (type_ec) {
            return fail("Cannot read " + path.string() + ".");
        }
        if (size > 1024ull * 1024 * 1024) {
            return fail(path.filename().string() + " is too large to back up.");
        }
        if (size > 2ull * 1024 * 1024 * 1024 - total) {
            return fail("The saved games are too large to back up.");
        }
        total += size;
        files.push_back({ name, size });
        if (files.size() > 60000) {
            return fail("There are too many saved-game files to back up.");
        }
    }
    if (ec) {
        return fail("Cannot read the saved games: " + ec.message());
    }

    std::sort(files.begin(), files.end(),
        [](const BackupFile& left, const BackupFile& right) { return left.name < right.name; });
    return true;
}

static int launcher_backup_saves_impl(const char* install_dir, int32_t game, char* out_path, int32_t out_size)
{
    clear_messages();
    set_status("Backing up saves...");

    if (out_path != NULL && out_size > 0) {
        out_path[0] = '\0';
    }

    if (install_dir == NULL || install_dir[0] == '\0') {
        fail("No install folder was provided.");
        return LAUNCHER_ERROR;
    }
    if (game != LAUNCHER_GAME_FALLOUT1 && game != LAUNCHER_GAME_FALLOUT2) {
        fail("No game was selected.");
        return LAUNCHER_ERROR;
    }
    const fs::path root(install_dir);
    if (!check_install_root(root)) {
        return LAUNCHER_ERROR;
    }
    if (!recover_save_import(root)) {
        return LAUNCHER_ERROR;
    }

    const fs::path saves = savegame_root(root);
    std::vector<BackupFile> files;
    if (!savegame_files(saves, files)) {
        return LAUNCHER_ERROR;
    }
    if (files.empty()) {
        fail("No saved games to back up.");
        return LAUNCHER_ERROR;
    }

    const fs::path backups = root / "Backups";
    std::error_code ec;
    const fs::file_status backups_status = fs::symlink_status(backups, ec);
    if (!ec && (fs::is_symlink(backups_status) || !fs::is_directory(backups_status))) {
        fail("Cannot use " + backups.string() + ": it is not a folder.");
        return LAUNCHER_ERROR;
    }
    ec.clear();
    fs::create_directories(backups, ec);
    if (ec) {
        fail("Cannot create " + backups.string() + ".");
        return LAUNCHER_ERROR;
    }

    int64_t number = next_backup_number(backups);
    if (number < 0) {
        fail("There are too many backups to name a new one.");
        return LAUNCHER_ERROR;
    }
    const fs::path target = backups / (backup_name(game, number) + ".zip");
    if (out_path != NULL && out_size > 0
        && target.string().size() >= static_cast<size_t>(out_size)) {
        // Refused before anything is written, so the caller never holds a
        // truncated path to a backup it cannot find.
        fail("The backup path does not fit the buffer provided.");
        return LAUNCHER_ERROR;
    }

    uint64_t total = 0;
    for (const BackupFile& file : files) {
        total += file.size;
    }
    if (!require_free_space(backups, total + files.size() * 256)) {
        return LAUNCHER_ERROR;
    }

    // Streamed to a temporary file beside the target, never held in memory
    // and never written through a link; the finished backup takes its name
    // by hard link, which fails rather than replacing an existing backup.
    fs::path temporary;
    FILE* out = nullptr;
    for (int attempt = 0; attempt < 100 && out == nullptr; attempt++) {
        temporary = backups / (".vaultos-backup-" + random_suffix() + ".tmp");
        const int fd = open(temporary.string().c_str(),
            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
        if (fd != -1) {
            out = fdopen(fd, "wb");
            if (out == nullptr) {
                close(fd);
            }
        } else if (errno != EEXIST) {
            break;
        }
    }
    if (out == nullptr) {
        fail("Cannot write a backup in " + backups.string()
            + ". The device may be out of storage.");
        return LAUNCHER_ERROR;
    }

    struct CentralEntry {
        std::string name;
        uint32_t crc = 0;
        uint32_t size = 0;
        uint32_t offset = 0;
    };
    std::vector<CentralEntry> central;
    uint64_t offset = 0;
    bool ok = true;
    std::vector<unsigned char> block(64 * 1024);

    auto write_bytes = [&out, &offset](const void* data, size_t size) {
        if (size != 0 && std::fwrite(data, 1, size, out) != size) {
            return false;
        }
        offset += size;
        return offset <= 0xFFFFFFFFull;
    };

    for (const BackupFile& file : files) {
        const fs::path source = saves / fs::path(file.name);
        const std::string entry_name = "SAVEGAME/" + file.name;
        if (entry_name.size() > 0xFFFF) {
            ok = fail("A saved-game file name is too long to back up.");
            break;
        }

        // First pass: the CRC the header needs, with the size checked
        // against the listing. Second pass below writes the data and
        // checks both again, so a file changing under the backup is
        // caught rather than truncated into it.
        uint32_t crc = 0;
        {
            std::ifstream input(source, std::ios::binary);
            if (!input) {
                ok = fail("Cannot read " + source.string() + ".");
                break;
            }
            uLong running = crc32(0L, Z_NULL, 0);
            uint64_t read_total = 0;
            while (true) {
                input.read(reinterpret_cast<char*>(block.data()),
                    static_cast<std::streamsize>(block.size()));
                const std::streamsize read = input.gcount();
                if (read > 0) {
                    running = crc32(running, block.data(), static_cast<uInt>(read));
                    read_total += static_cast<uint64_t>(read);
                }
                if (input.eof()) {
                    break;
                }
                if (!input) {
                    ok = fail("Cannot read " + source.string() + ".");
                    break;
                }
            }
            if (!ok) {
                break;
            }
            if (read_total != file.size) {
                ok = fail(source.filename().string()
                    + " changed while it was being backed up.");
                break;
            }
            crc = static_cast<uint32_t>(running);
        }

        CentralEntry entry;
        entry.name = entry_name;
        entry.crc = crc;
        entry.size = static_cast<uint32_t>(file.size);
        entry.offset = static_cast<uint32_t>(offset);

        ok = write_u32(out, 0x04034b50)
            && write_u16(out, 20) && write_u16(out, 0) && write_u16(out, 0)
            && write_u16(out, 0) && write_u16(out, 0)
            && write_u32(out, entry.crc)
            && write_u32(out, entry.size)
            && write_u32(out, entry.size)
            && write_u16(out, static_cast<uint16_t>(entry_name.size()))
            && write_u16(out, 0)
            && write_bytes(entry_name.data(), entry_name.size());
        // The header helpers do not advance `offset`; account for them.
        offset += 30;
        if (!ok || offset > 0xFFFFFFFFull) {
            if (ok) {
                ok = fail("The saved games are too large to back up.");
            }
            break;
        }

        std::ifstream input(source, std::ios::binary);
        if (!input) {
            ok = fail("Cannot read " + source.string() + ".");
            break;
        }
        uLong running = crc32(0L, Z_NULL, 0);
        uint64_t read_total = 0;
        while (ok) {
            input.read(reinterpret_cast<char*>(block.data()),
                static_cast<std::streamsize>(block.size()));
            const std::streamsize read = input.gcount();
            if (read > 0) {
                running = crc32(running, block.data(), static_cast<uInt>(read));
                read_total += static_cast<uint64_t>(read);
                ok = write_bytes(block.data(), static_cast<size_t>(read));
                if (!ok) {
                    ok = fail("Cannot write the backup. The device may be out of storage.");
                }
            }
            if (input.eof()) {
                break;
            }
            if (!input) {
                ok = fail("Cannot read " + source.string() + ".");
                break;
            }
        }
        if (!ok) {
            break;
        }
        if (read_total != file.size || static_cast<uint32_t>(running) != crc) {
            ok = fail(source.filename().string()
                + " changed while it was being backed up.");
            break;
        }
        central.push_back(entry);
    }

    const uint64_t directory_offset = offset;
    if (ok) {
        for (const CentralEntry& entry : central) {
            ok = write_u32(out, 0x02014b50)
                && write_u16(out, 20) && write_u16(out, 20) && write_u16(out, 0)
                && write_u16(out, 0) && write_u16(out, 0) && write_u16(out, 0)
                && write_u32(out, entry.crc)
                && write_u32(out, entry.size)
                && write_u32(out, entry.size)
                && write_u16(out, static_cast<uint16_t>(entry.name.size()))
                && write_u16(out, 0) && write_u16(out, 0) && write_u16(out, 0)
                && write_u16(out, 0) && write_u32(out, 0)
                && write_u32(out, entry.offset)
                && write_bytes(entry.name.data(), entry.name.size());
            offset += 46;
            if (!ok || offset > 0xFFFFFFFFull) {
                if (ok) {
                    ok = fail("The saved games are too large to back up.");
                }
                break;
            }
        }
    }

    if (ok) {
        const uint64_t directory_size = offset - directory_offset;
        const uint16_t count = static_cast<uint16_t>(central.size());
        ok = directory_size <= 0xFFFFFFFFull && directory_offset <= 0xFFFFFFFFull
            && write_u32(out, 0x06054b50)
            && write_u16(out, 0) && write_u16(out, 0)
            && write_u16(out, count) && write_u16(out, count)
            && write_u32(out, static_cast<uint32_t>(directory_size))
            && write_u32(out, static_cast<uint32_t>(directory_offset))
            && write_u16(out, 0);
        if (!ok && last_error_text().empty()) {
            fail("Cannot write the backup. The device may be out of storage.");
        }
    }

    if (!ok && last_error_text().empty()) {
        fail("Cannot write the backup. The device may be out of storage.");
    }
    if (!finish_output(out) && ok) {
        ok = fail("Cannot write the backup. The device may be out of storage.");
    }

    if (!ok) {
        std::error_code remove_ec;
        fs::remove(temporary, remove_ec);
        return LAUNCHER_ERROR;
    }

    fs::path final_target = target;
    for (int attempt = 0; attempt < 100; attempt++) {
        if (link(temporary.string().c_str(), final_target.string().c_str()) == 0) {
            break;
        }
        if (errno != EEXIST) {
            std::error_code remove_ec;
            fs::remove(temporary, remove_ec);
            fail("Cannot write " + final_target.string()
                + ". The device may be out of storage.");
            return LAUNCHER_ERROR;
        }
        number++;
        final_target = backups / (backup_name(game, number) + ".zip");
        if (out_path != NULL && out_size > 0
            && final_target.string().size() >= static_cast<size_t>(out_size)) {
            std::error_code remove_ec;
            fs::remove(temporary, remove_ec);
            fail("The backup path does not fit the buffer provided.");
            return LAUNCHER_ERROR;
        }
        if (attempt == 99) {
            std::error_code remove_ec;
            fs::remove(temporary, remove_ec);
            fail("Cannot name a new backup that does not replace an old one.");
            return LAUNCHER_ERROR;
        }
    }
    {
        std::error_code remove_ec;
        fs::remove(temporary, remove_ec);
    }
    sync_directory(backups);

    if (out_path != NULL && out_size > 0) {
        std::snprintf(out_path, static_cast<size_t>(out_size), "%s",
            final_target.string().c_str());
    }

    set_status("Saves backed up.");
    return LAUNCHER_OK;
}

// The slots the game writes, SLOT01 to SLOT10. A backup naming another folder
// holds saves the engine cannot read, so it is not restored.
bool is_save_slot(const std::string& name)
{
    const std::string upper = upper_ascii(name);
    if (upper.size() != 6 || upper.compare(0, 4, "SLOT") != 0) {
        return false;
    }
    if (upper[4] < '0' || upper[4] > '9' || upper[5] < '0' || upper[5] > '9') {
        return false;
    }
    const int number = (upper[4] - '0') * 10 + (upper[5] - '0');
    return number >= 1 && number <= 10;
}

static int launcher_import_saves_impl(const char* zip_path, const char* install_dir)
{
    clear_messages();
    g_progress_done.store(0);
    g_progress_total.store(0);
    set_status("Opening backup...");

    if (zip_path == NULL || zip_path[0] == '\0') {
        fail("No backup was selected.");
        return LAUNCHER_ERROR;
    }

    if (install_dir == NULL || install_dir[0] == '\0') {
        fail("No install folder was provided.");
        return LAUNCHER_ERROR;
    }
    const fs::path destination(install_dir);
    if (!check_install_root(destination)) {
        return LAUNCHER_ERROR;
    }
    // A stopped earlier import is settled first, so its previous folder is
    // never the thing this import deletes.
    if (!recover_save_import(destination)) {
        return LAUNCHER_ERROR;
    }

    std::ifstream archive;
    std::vector<ZipEntry> entries;
    if (!load_archive(zip_path, archive, entries)) {
        return LAUNCHER_ERROR;
    }

    bool found = false;
    const std::string prefix = find_tree_prefix(entries, "savegame/", found);
    if (!found) {
        fail("This archive has no SAVEGAME folder.");
        return LAUNCHER_ERROR;
    }

    struct SaveFile {
        const ZipEntry* entry;
        std::string relative; // SLOTnn/<file>, canonical slot spelling
    };

    std::vector<SaveFile> files;
    uint64_t total_bytes = 0;
    std::unordered_map<std::string, std::string> seen;
    bool declares_save = false;

    for (const ZipEntry& entry : entries) {
        if (lower_ascii(entry.name).compare(0, prefix.size(), lower_ascii(prefix)) != 0) {
            continue;
        }

        const std::string relative = entry.name.substr(prefix.size());
        if (lower_ascii(relative).rfind("savegame/", 0) != 0) {
            continue;
        }
        const std::string name = relative.substr(sizeof("savegame/") - 1);
        const size_t slot_end = name.find('/');
        if (slot_end == std::string::npos) {
            continue;
        }
        const std::string slot = name.substr(0, slot_end);
        if (!is_save_slot(slot)) {
            continue;
        }
        const std::string rest = name.substr(slot_end + 1);
        if (rest.empty() || is_save_adjacent(lower_ascii(rest))) {
            continue;
        }

        std::string canonical_slot = upper_ascii(slot);
        std::string canonical_rest = lower_ascii(rest) == "save.dat" ? "SAVE.DAT" : rest;
        const std::string canonical = canonical_slot + "/" + canonical_rest;
        if (seen.count(collision_key(canonical)) != 0) {
            fail("This archive holds two files with the same name ("
                + quote(canonical) + ").");
            return LAUNCHER_ERROR;
        }
        seen.emplace(collision_key(canonical), canonical);
        if (canonical_rest == "SAVE.DAT") {
            declares_save = true;
        }
        if (entry.uncompressed_size > 512ull * 1024 * 1024
            || entry.uncompressed_size > 1024ull * 1024 * 1024 - total_bytes) {
            fail("This archive holds too much save data to restore.");
            return LAUNCHER_ERROR;
        }
        files.push_back({ &entry, canonical });
        total_bytes += entry.uncompressed_size;
    }

    if (files.empty() || !declares_save) {
        fail("This archive has no saves the game can read.");
        return LAUNCHER_ERROR;
    }

    const fs::path saves = savegame_root(destination);
    const fs::path parent = saves.parent_path();
    std::error_code ec;
    const fs::file_status parent_status = fs::symlink_status(parent, ec);
    if (!ec && (fs::is_symlink(parent_status) || !fs::is_directory(parent_status))) {
        fail("Cannot use " + parent.string() + ": it is not a folder.");
        return LAUNCHER_ERROR;
    }
    ec.clear();
    fs::create_directories(parent, ec);
    if (ec) {
        fail("Cannot write " + parent.string() + ". The device may be out of storage.");
        return LAUNCHER_ERROR;
    }
    if (!require_free_space(parent, total_bytes)) {
        return LAUNCHER_ERROR;
    }

    // Unpacked beside the real saves under a fresh name and swapped in at
    // the end under a journal, so an archive that turns out to be damaged
    // or a process that stops half way leaves the saves it would have
    // replaced exactly as they were, and recovery can tell which state
    // the swap reached.
    const std::string staging_name = "SAVEGAME.importing-" + random_suffix();
    const std::string previous_name = "SAVEGAME.previous-" + random_suffix();
    const fs::path staging = parent / staging_name;
    const fs::path previous = parent / previous_name;
    const fs::path journal = parent / ".vaultos-save-import";

    if (!fs::create_directory(staging, ec) || ec) {
        fail("Cannot write " + staging.string() + ". The device may be out of storage.");
        return LAUNCHER_ERROR;
    }
    auto discard_staging = [&staging]() {
        remove_tree_if_plain(staging);
    };

    g_progress_total.store(std::max<uint64_t>(total_bytes, 1));
    set_status("Restoring saves...");

    for (const SaveFile& file : files) {
        if (!extract_entry(archive, *file.entry, staging / fs::path(file.relative),
                staging)) {
            archive.close();
            discard_staging();
            return LAUNCHER_ERROR;
        }
    }
    archive.close();

    // At least one slot must hold a save the engine can actually read, or
    // the archive replaces real saves with junk.
    if (!folder_has_plausible_save(staging)) {
        discard_staging();
        fail("This archive has no saves the game can read.");
        return LAUNCHER_ERROR;
    }
    sync_directory_tree(staging);

    ec.clear();
    const bool had_saves = fs::is_directory(saves, ec)
        && !fs::is_symlink(fs::symlink_status(saves, ec));
    ec.clear();
    const fs::file_status saves_status = fs::symlink_status(saves, ec);
    if (!ec && !had_saves) {
        discard_staging();
        fail("Cannot replace " + saves.string()
            + ": a file is where the save folder belongs. Remove it and try again.");
        return LAUNCHER_ERROR;
    }
    ec.clear();

    auto write_journal = [&journal, &staging_name, &previous_name, had_saves](
                             const char* state) {
        return write_text_file(journal,
            std::string("VaultOS save import\n") + state + "\n" + staging_name + "\n"
                + previous_name + "\n" + (had_saves ? "1\n" : "0\n"));
    };

    if (!write_journal("prepared")) {
        discard_staging();
        return LAUNCHER_ERROR;
    }
    sync_directory(parent);

    if (!write_journal("swapping")) {
        discard_staging();
        remove_tree_if_plain(journal);
        return LAUNCHER_ERROR;
    }
    sync_directory(parent);

    if (had_saves) {
        fs::rename(saves, previous, ec);
        if (ec) {
            discard_staging();
            remove_tree_if_plain(journal);
            fail("Cannot replace " + saves.string() + ".");
            return LAUNCHER_ERROR;
        }
        sync_directory(parent);
    }

    fs::rename(staging, saves, ec);
    if (ec) {
        // Put the old saves back before reporting anything.
        std::error_code restore_ec;
        if (had_saves) {
            fs::rename(previous, saves, restore_ec);
            sync_directory(parent);
        }
        discard_staging();
        if (!restore_ec) {
            remove_tree_if_plain(journal);
        }
        fail("Cannot replace " + saves.string() + "."
            + (restore_ec ? " The previous saves are kept at " + previous.string() + "."
                          : ""));
        return LAUNCHER_ERROR;
    }
    sync_directory(parent);

    if (!write_journal("committed")) {
        // The new saves are in place; the journal stays in `swapping`, so
        // recovery would restore the previous saves rather than lose both.
        // Report the failure with the previous copy named.
        fail("The saves were restored, but the import could not be finished. "
            "The previous saves are kept at " + previous.string() + ".");
        return LAUNCHER_ERROR;
    }
    sync_directory(parent);

    if (had_saves && !remove_tree_if_plain(previous)) {
        // Committed: recovery removes the previous folder next launch.
        set_status("Saves restored.");
        g_progress_done.store(g_progress_total.load());
        return LAUNCHER_OK;
    }
    remove_tree_if_plain(journal);

    if (!ensure_save_directories(destination)) {
        return LAUNCHER_ERROR;
    }

    g_progress_done.store(g_progress_total.load());
    set_status("Saves restored.");
    return LAUNCHER_OK;
}

// A failure that repeats writes a line every time it is tried, and the note sits
// in Documents beside the game files, so it has to be bounded. It is bounded
// here rather than in each writer, so both engines keep the same limit.
static void launcher_trim_log_impl(const char* path, int32_t limit, int32_t keep)
{
    if (path == NULL || path[0] == '\0' || limit <= 0 || keep <= 0 || keep >= limit) {
        return;
    }

    // One trim at a time, and the file is re-checked before the rename: a
    // line appended while the tail was being read is not silently lost.
    static std::mutex trim_mutex;
    std::lock_guard<std::mutex> lock(trim_mutex);

    const fs::path target(path);
    struct stat before;
    if (lstat(path, &before) != 0 || !S_ISREG(before.st_mode)
        || before.st_size <= limit) {
        return; // missing, a link, or already short: left alone
    }
    const uint64_t size = static_cast<uint64_t>(before.st_size);

    const int input = open(path, O_RDONLY | O_NOFOLLOW);
    if (input == -1) {
        return;
    }
    std::string tail(static_cast<size_t>(keep), '\0');
    size_t read_total = 0;
    bool read_ok = true;
    while (read_total < tail.size()) {
        const ssize_t chunk = pread(input, &tail[read_total],
            tail.size() - read_total,
            static_cast<off_t>(size - static_cast<uint64_t>(keep) + read_total));
        if (chunk <= 0) {
            read_ok = false;
            break;
        }
        read_total += static_cast<size_t>(chunk);
    }
    close(input);
    if (!read_ok) {
        return;
    }

    // From the start of a line, so the note still reads as whole entries. A
    // tail with no line boundary in it is one partial line and is dropped
    // rather than kept as a fragment.
    const size_t newline = tail.find('\n');
    if (newline == std::string::npos) {
        tail.clear();
    } else if (newline + 1 < tail.size()) {
        tail.erase(0, newline + 1);
    } else {
        tail.clear();
    }

    // Written beside the log under a fresh name and renamed over it: the
    // log is trimmed because something just failed, the worst moment to
    // empty the file it is about to write to.
    fs::path temporary;
    int output = -1;
    for (int attempt = 0; attempt < 100 && output == -1; attempt++) {
        temporary = target.string() + ".trim-" + random_suffix();
        output = open(temporary.string().c_str(),
            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
        if (output == -1 && errno != EEXIST) {
            return;
        }
    }
    if (output == -1) {
        return;
    }

    bool ok = true;
    size_t written = 0;
    while (ok && written < tail.size()) {
        const ssize_t chunk = write(output, tail.data() + written, tail.size() - written);
        if (chunk <= 0) {
            ok = false;
        } else {
            written += static_cast<size_t>(chunk);
        }
    }
    if (ok && fchmod(output, before.st_mode & 0777) != 0) {
        ok = false;
    }
    if (ok && fsync(output) != 0) {
        ok = false;
    }
    if (close(output) != 0) {
        ok = false;
    }
    if (!ok) {
        std::error_code ec;
        fs::remove(temporary, ec);
        return;
    }

    struct stat after;
    if (lstat(path, &after) != 0 || after.st_dev != before.st_dev
        || after.st_ino != before.st_ino || after.st_size != before.st_size
        || after.st_mtime != before.st_mtime) {
        // The log changed under the trim; leave it for the next one.
        std::error_code ec;
        fs::remove(temporary, ec);
        return;
    }

    std::error_code ec;
    fs::rename(temporary, target, ec);
    if (ec) {
        std::error_code remove_ec;
        fs::remove(temporary, remove_ec);
        return;
    }
    sync_directory(target.parent_path());
}

static int launcher_write_options_impl(const char* install_dir, const LauncherOptions* options)
{
    LauncherOptions defaults;
    if (options == NULL) {
        launcher_default_options(&defaults);
        options = &defaults;
    }

    clear_messages();

    if (install_dir == NULL || install_dir[0] == '\0') {
        fail("No install folder was provided.");
        return LAUNCHER_ERROR;
    }

    fs::path destination(install_dir);
    if (!check_install_root(destination)) {
        return LAUNCHER_ERROR;
    }
    if (!recover_save_import(destination)) {
        return LAUNCHER_ERROR;
    }
    InstallLayout layout = detect_layout(destination);
    if (!layout_is_complete(layout, options->game)) {
        fail("Install the game data first (" + describe_missing(layout, options->game) + " missing).");
        return LAUNCHER_ERROR;
    }

    if (!ensure_save_directories(destination)) {
        return LAUNCHER_ERROR;
    }

    if (!write_configs(destination, layout, *options)) {
        return LAUNCHER_ERROR;
    }

    set_status("Settings saved.");
    return LAUNCHER_OK;
}

static int64_t launcher_language_pack_bytes_impl(int32_t language)
{
    if (language < 0 || language > LAUNCHER_LANGUAGE_SPANISH) {
        return 0;
    }

    return g_pack_bytes[language].load();
}

static int64_t launcher_language_pack_largest_impl(void)
{
    return g_pack_largest.load();
}

static double launcher_progress_impl(void)
{
    uint64_t total = g_progress_total.load();
    if (total == 0) {
        return 0.0;
    }
    uint64_t done = g_progress_done.load();
    double progress = static_cast<double>(done) / static_cast<double>(total);
    return std::max(0.0, std::min(1.0, progress));
}

static const char* launcher_status_impl(void)
{
    static thread_local std::string copy;
    copy = copy_message(g_status);
    return copy.c_str();
}

static const char* launcher_last_error_impl(void)
{
    static thread_local std::string copy;
    copy = copy_message(g_error);
    return copy.c_str();
}

// ---------------------------------------------------------------------------
// C API boundary
//
// No exception crosses into Swift or the engines, and no two mutating
// operations run at once: the second is refused with an error it can show,
// rather than racing the first operation's journal, progress and messages.
// ---------------------------------------------------------------------------

namespace {

template <typename Function>
int run_mutating(Function&& function)
{
    OperationGuard guard;
    if (!guard.locked) {
        fail("Another launcher operation is already running.");
        return LAUNCHER_ERROR;
    }
    try {
        return function();
    } catch (const std::bad_alloc&) {
        fail("There is not enough memory to finish this operation.");
        return LAUNCHER_ERROR;
    } catch (...) {
        fail("The operation could not be completed.");
        return LAUNCHER_ERROR;
    }
}

} // namespace

void launcher_default_options(LauncherOptions* options)
{
    try {
        launcher_default_options_impl(options);
    } catch (...) {
        if (options != NULL) {
            std::memset(options, 0, sizeof(*options));
        }
    }
}

void launcher_scan(const char* install_dir, int32_t game, LauncherInstallInfo* info)
{
    try {
        launcher_scan_impl(install_dir, game, info);
    } catch (...) {
        if (info != NULL) {
            std::memset(info, 0, sizeof(*info));
        }
    }
}

int32_t launcher_save_slot_kind(int32_t slot)
{
    try {
        return launcher_save_slot_kind_impl(slot);
    } catch (...) {
        return LAUNCHER_SAVE_MANUAL;
    }
}

int32_t launcher_save_kind(const char* name)
{
    try {
        return launcher_save_kind_impl(name);
    } catch (...) {
        return LAUNCHER_SAVE_MANUAL;
    }
}

int launcher_recover_install(const char* install_dir)
{
    return run_mutating([install_dir]() {
        return launcher_recover_install_impl(install_dir);
    });
}

int launcher_recover_saves(const char* install_dir)
{
    return run_mutating([install_dir]() {
        clear_messages();
        if (install_dir == NULL || install_dir[0] == '\0') {
            fail("No install folder was provided.");
            return LAUNCHER_ERROR;
        }
        if (!check_install_root(fs::path(install_dir))) {
            return LAUNCHER_ERROR;
        }
        return recover_save_import(fs::path(install_dir)) ? LAUNCHER_OK : LAUNCHER_ERROR;
    });
}

int launcher_install_zip(const char* zip_path, const char* install_dir,
    const LauncherOptions* options)
{
    return run_mutating([zip_path, install_dir, options]() {
        return launcher_install_zip_impl(zip_path, install_dir, options);
    });
}

int launcher_install_language_pack(const char* zip_path, const char* install_dir,
    int32_t* out_languages)
{
    return run_mutating([zip_path, install_dir, out_languages]() {
        return launcher_install_language_pack_impl(zip_path, install_dir, out_languages);
    });
}

int launcher_backup_saves(const char* install_dir, int32_t game, char* out_path,
    int32_t out_size)
{
    return run_mutating([install_dir, game, out_path, out_size]() {
        return launcher_backup_saves_impl(install_dir, game, out_path, out_size);
    });
}

int launcher_import_saves(const char* zip_path, const char* install_dir)
{
    return run_mutating([zip_path, install_dir]() {
        return launcher_import_saves_impl(zip_path, install_dir);
    });
}

void launcher_trim_log(const char* path, int32_t limit, int32_t keep)
{
    try {
        launcher_trim_log_impl(path, limit, keep);
    } catch (...) {
        // A log that cannot be trimmed is left as it is.
    }
}

int launcher_write_options(const char* install_dir, const LauncherOptions* options)
{
    return run_mutating([install_dir, options]() {
        return launcher_write_options_impl(install_dir, options);
    });
}

int64_t launcher_language_pack_bytes(int32_t language)
{
    try {
        return launcher_language_pack_bytes_impl(language);
    } catch (...) {
        return 0;
    }
}

int64_t launcher_language_pack_largest(void)
{
    try {
        return launcher_language_pack_largest_impl();
    } catch (...) {
        return 0;
    }
}

double launcher_progress(void)
{
    try {
        return launcher_progress_impl();
    } catch (...) {
        return 0.0;
    }
}

const char* launcher_status(void)
{
    try {
        return launcher_status_impl();
    } catch (...) {
        return "";
    }
}

const char* launcher_last_error(void)
{
    try {
        return launcher_last_error_impl();
    } catch (...) {
        return "";
    }
}

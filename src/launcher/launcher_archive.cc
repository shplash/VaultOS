#include "launcher/launcher_archive.h"

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;

namespace {

// The same limits the disc reader keeps, so no archive can fill the device
// before the game data is even looked at.
const size_t kMaxFiles = 50000;
const uint64_t kMaxTotalBytes = 4ull * 1024ull * 1024ull * 1024ull;
const uint64_t kMaxFileBytes = 2ull * 1024ull * 1024ull * 1024ull;
const size_t kBlockSize = 64 * 1024;

std::string message_of(struct archive* reader)
{
    const char* message = archive_error_string(reader);
    return message != nullptr && message[0] != '\0' ? std::string(message) : std::string();
}

// What went wrong, in words the launcher can show: the reader's own words when
// it has any, and the encrypted case named rather than left as a code.
std::string describe(struct archive* reader, const char* path)
{
    if (archive_read_has_encrypted_entries(reader) == 1) {
        return "This archive is encrypted. Unpack it on a computer first, or import the game folder itself.";
    }

    const std::string file = fs::path(path).filename().string();
    const std::string detail = message_of(reader);
    if (detail.empty()) {
        return "Cannot read " + file + ". It may be damaged.";
    }
    return "Cannot read " + file + ": " + detail + ".";
}

// The 7z and RAR readers, and nothing else: an archive of another format is
// refused with the reader's own message rather than guessed at.
bool open_reader(const char* path, struct archive** reader, std::string* error)
{
    struct archive* opened = archive_read_new();
    if (opened == nullptr) {
        *error = "Cannot start the archive reader.";
        return false;
    }

    archive_read_support_filter_none(opened);
    archive_read_support_format_7zip(opened);
    archive_read_support_format_rar(opened);
    archive_read_support_format_rar5(opened);

    if (archive_read_open_filename(opened, path, kBlockSize) != ARCHIVE_OK) {
        *error = describe(opened, path);
        archive_read_free(opened);
        return false;
    }

    *reader = opened;
    return true;
}

// A name as this project writes paths, or nothing when it would leave the
// folder the archive is unpacked into: an absolute path, a drive letter or a
// `..` anywhere in it is never followed.
bool safe_name(const std::string& raw, std::string* name)
{
    std::string value;
    value.reserve(raw.size());

    for (char character : raw) {
        if (character == '\\') {
            value += '/'; // an archive written on Windows names folders this way
        } else if (static_cast<unsigned char>(character) < 0x20
            || static_cast<unsigned char>(character) == 0x7F) {
            return false; // a control character has no place in a file name
        } else {
            value += character;
        }
    }

    // "./data/art" and "data/art" are the same file.
    while (value.compare(0, 2, "./") == 0) {
        value.erase(0, 2);
    }

    if (value.empty() || value.size() > 1024 || value[0] == '/') {
        return false;
    }
    if (value.size() >= 2 && value[1] == ':') {
        return false;
    }

    size_t start = 0;
    while (true) {
        const size_t slash = value.find('/', start);
        const std::string part = value.substr(start,
            slash == std::string::npos ? std::string::npos : slash - start);
        if (part.empty() || part == "." || part == ".." || part.size() > 255
            || part.find(':') != std::string::npos
            || part.back() == '.' || part.back() == ' ') {
            return false;
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }

    *name = value;
    return true;
}

// Only the data of an archive is written. A folder, a link or a device node is
// never created, so nothing an archive holds can point outside the folder it is
// unpacked into.
bool is_regular(struct archive_entry* entry)
{
    if (archive_entry_symlink(entry) != nullptr || archive_entry_hardlink(entry) != nullptr) {
        return false;
    }

    switch (archive_entry_filetype(entry)) {
    case AE_IFDIR:
    case AE_IFLNK:
    case AE_IFBLK:
    case AE_IFCHR:
    case AE_IFIFO:
    case AE_IFSOCK:
        return false;
    default:
        // A 7z or RAR archive written on Windows carries no file type, and
        // everything in it is a file.
        return true;
    }
}

bool is_valid_utf8(const std::string& value)
{
    size_t index = 0;
    while (index < value.size()) {
        const unsigned char lead = static_cast<unsigned char>(value[index]);
        if (lead < 0x80) {
            index++;
            continue;
        }
        size_t length = 0;
        uint32_t code = 0;
        uint32_t minimum = 0;
        if ((lead & 0xE0) == 0xC0) { length = 2; code = lead & 0x1F; minimum = 0x80; }
        else if ((lead & 0xF0) == 0xE0) { length = 3; code = lead & 0x0F; minimum = 0x800; }
        else if ((lead & 0xF8) == 0xF0) { length = 4; code = lead & 0x07; minimum = 0x10000; }
        else return false;
        if (index + length > value.size()) {
            return false;
        }
        for (size_t at = 1; at < length; at++) {
            const unsigned char next = static_cast<unsigned char>(value[index + at]);
            if ((next & 0xC0) != 0x80) {
                return false;
            }
            code = (code << 6) | (next & 0x3F);
        }
        if (code < minimum || code > 0x10FFFF
            || (code >= 0xD800 && code <= 0xDFFF)) {
            return false;
        }
        index += length;
    }
    return true;
}

// Names one case-insensitive, normalising filesystem would store as one
// file must collide here, before either is written.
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
        }
        index += length;
        if (code >= 0x0300 && code <= 0x036F) {
            continue;
        }
        if (code < 0x80) {
            key += static_cast<char>(std::tolower(static_cast<unsigned char>(code)));
            continue;
        }
        const char* base = nullptr;
        if ((code >= 0xC0 && code <= 0xC5) || (code >= 0xE0 && code <= 0xE5)) base = "a";
        else if (code == 0xC6 || code == 0xE6) base = "ae";
        else if (code == 0xC7 || code == 0xE7) base = "c";
        else if ((code >= 0xC8 && code <= 0xCB) || (code >= 0xE8 && code <= 0xEB)) base = "e";
        else if ((code >= 0xCC && code <= 0xCF) || (code >= 0xEC && code <= 0xEF)) base = "i";
        else if (code == 0xD1 || code == 0xF1) base = "n";
        else if ((code >= 0xD2 && code <= 0xD6) || (code >= 0xF2 && code <= 0xF6)
            || code == 0xD8 || code == 0xF8) base = "o";
        else if (code == 0x152 || code == 0x153) base = "oe";
        else if (code == 0xDF) base = "ss";
        else if ((code >= 0xD9 && code <= 0xDC) || (code >= 0xF9 && code <= 0xFC)) base = "u";
        else if (code == 0xDD || code == 0xFD || code == 0xFF) base = "y";
        if (base != nullptr) {
            key += base;
        } else if (code < 0x800) {
            key += static_cast<char>(0xC0 | (code >> 6));
            key += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            key += static_cast<char>(0xE0 | ((code >> 12) & 0x0F));
            key += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            key += static_cast<char>(0x80 | (code & 0x3F));
        }
    }
    return key;
}

// The entry's name in UTF-8, or nothing when the archive does not carry a
// usable one. A non-UTF-8 name is refused rather than written under a
// mangled spelling that collides with another file.
bool entry_name(struct archive_entry* entry, std::string* name)
{
    const char* utf8 = archive_entry_pathname_utf8(entry);
    const char* stored = utf8 != nullptr ? utf8 : archive_entry_pathname(entry);
    if (stored == nullptr || stored[0] == '\0' || !is_valid_utf8(stored)) {
        return false;
    }
    return safe_name(stored, name);
}

bool ensure_directories_under(const fs::path& root, const fs::path& target, std::string* error)
{
    const fs::path relative = target.lexically_relative(root);
    if (relative.empty() || relative == ".") {
        return true;
    }
    if (*relative.begin() == "..") {
        *error = "Cannot write outside " + root.string() + ".";
        return false;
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
                *error = "Cannot write through " + current.string() + ": it is not a folder.";
                return false;
            }
            continue;
        }
        ec.clear();
        if (!fs::create_directory(current, ec) && ec) {
            *error = "Cannot create " + current.string() + ".";
            return false;
        }
    }
    return true;
}

} // namespace

namespace {
bool archive_open_impl(const char* path, std::vector<LauncherArchiveEntry>* entries,
    std::string* error)
{
    if (error != nullptr) {
        error->clear();
    }

    if (entries == nullptr) {
        if (error != nullptr) {
            *error = "No place to list the archive in.";
        }
        return false;
    }
    entries->clear();

    if (path == nullptr || path[0] == '\0') {
        if (error != nullptr) {
            *error = "No archive was selected.";
        }
        return false;
    }

    struct archive* reader = nullptr;
    std::string reason;
    if (!open_reader(path, &reader, &reason)) {
        if (error != nullptr) {
            *error = reason;
        }
        return false;
    }

    uint64_t total = 0;
    std::unordered_map<std::string, std::string> seen;
    std::unordered_set<std::string> seen_folders;
    while (true) {
        struct archive_entry* entry = nullptr;
        const int status = archive_read_next_header(reader, &entry);
        if (status == ARCHIVE_EOF) {
            break;
        }
        if (status != ARCHIVE_OK) {
            // A warning means the reader recovered from something; what it
            // recovered may not be the file the archive describes.
            reason = describe(reader, path);
            archive_read_free(reader);
            if (error != nullptr) {
                *error = reason;
            }
            return false;
        }

        if (!is_regular(entry)) {
            if (archive_read_data_skip(reader) != ARCHIVE_OK) {
                reason = describe(reader, path);
                archive_read_free(reader);
                if (error != nullptr) {
                    *error = reason;
                }
                return false;
            }
            continue;
        }

        std::string name;
        if (!entry_name(entry, &name)) {
            reason = "This archive holds a file name the launcher cannot use safely.";
            archive_read_free(reader);
            if (error != nullptr) {
                *error = reason;
            }
            return false;
        }

        if (!archive_entry_size_is_set(entry)) {
            reason = "This archive does not say how large " + name + " is.";
            archive_read_free(reader);
            if (error != nullptr) {
                *error = reason;
            }
            return false;
        }
        const la_int64_t size = archive_entry_size(entry);
        if (size < 0) {
            reason = "This archive is damaged.";
            archive_read_free(reader);
            if (error != nullptr) {
                *error = reason;
            }
            return false;
        }
        const uint64_t bytes = static_cast<uint64_t>(size);

        if (bytes > kMaxFileBytes) {
            reason = "A file in this archive is too large to unpack.";
            archive_read_free(reader);
            if (error != nullptr) {
                *error = reason;
            }
            return false;
        }

        if (entries->size() >= kMaxFiles) {
            reason = "This archive holds too many files.";
            archive_read_free(reader);
            if (error != nullptr) {
                *error = reason;
            }
            return false;
        }

        {
            const std::string key = collision_key(name);
            if (seen.count(key) != 0 || seen_folders.count(key) != 0) {
                reason = "This archive holds two files with the same name (" + name + ").";
                archive_read_free(reader);
                if (error != nullptr) {
                    *error = reason;
                }
                return false;
            }
            size_t slash = name.find('/');
            bool conflict = false;
            while (slash != std::string::npos) {
                const std::string folder_key = collision_key(name.substr(0, slash));
                if (seen.count(folder_key) != 0) {
                    conflict = true;
                    break;
                }
                seen_folders.insert(folder_key);
                slash = name.find('/', slash + 1);
            }
            if (conflict) {
                reason = "This archive holds a file and a folder with the same name (" + name + ").";
                archive_read_free(reader);
                if (error != nullptr) {
                    *error = reason;
                }
                return false;
            }
            seen.emplace(key, name);
        }

        if (bytes > kMaxTotalBytes - total) {
            reason = "This archive is too large.";
            archive_read_free(reader);
            if (error != nullptr) {
                *error = reason;
            }
            return false;
        }
        total += bytes;

        entries->push_back({ name, bytes });
        if (archive_read_data_skip(reader) != ARCHIVE_OK) {
            reason = describe(reader, path);
            archive_read_free(reader);
            if (error != nullptr) {
                *error = reason;
            }
            return false;
        }
    }

    archive_read_free(reader);

    if (entries->empty()) {
        if (error != nullptr) {
            *error = "This archive holds no files the launcher can read.";
        }
        return false;
    }

    return true;
}

bool archive_extract_impl(const char* path, const char* destination,
    LauncherArchiveProgress progress, void* context, std::string* error)
{
    if (error != nullptr) {
        error->clear();
    }

    if (destination == nullptr || destination[0] == '\0') {
        if (error != nullptr) {
            *error = "No place to unpack the archive into.";
        }
        return false;
    }
    if (path == nullptr || path[0] == '\0') {
        if (error != nullptr) {
            *error = "No archive was selected.";
        }
        return false;
    }

    const fs::path root(destination);
    std::error_code ec;
    const fs::file_status root_status = fs::symlink_status(root, ec);
    if (!ec && fs::is_symlink(root_status)) {
        if (error != nullptr) {
            *error = "Cannot unpack into " + root.string() + ": it is a link.";
        }
        return false;
    }
    ec.clear();
    fs::create_directories(root, ec);
    if (ec) {
        if (error != nullptr) {
            *error = "Cannot create " + root.string() + ".";
        }
        return false;
    }

    struct archive* reader = nullptr;
    std::string reason;
    if (!open_reader(path, &reader, &reason)) {
        if (error != nullptr) {
            *error = reason;
        }
        return false;
    }

    std::vector<char> block(kBlockSize);
    size_t files = 0;
    uint64_t total = 0;
    bool ok = true;
    std::unordered_map<std::string, std::string> seen;
    std::unordered_set<std::string> seen_folders;

    while (ok) {
        struct archive_entry* entry = nullptr;
        const int status = archive_read_next_header(reader, &entry);
        if (status == ARCHIVE_EOF) {
            break;
        }
        if (status != ARCHIVE_OK) {
            reason = describe(reader, path);
            ok = false;
            break;
        }

        if (!is_regular(entry)) {
            if (archive_read_data_skip(reader) != ARCHIVE_OK) {
                reason = describe(reader, path);
                ok = false;
            }
            continue;
        }

        std::string name;
        if (!entry_name(entry, &name)) {
            reason = "This archive holds a file name the launcher cannot use safely.";
            ok = false;
            break;
        }

        if (files >= kMaxFiles) {
            reason = "This archive holds too many files.";
            ok = false;
            break;
        }
        files++;

        if (!archive_entry_size_is_set(entry) || archive_entry_size(entry) < 0) {
            reason = "This archive does not say how large " + name + " is.";
            ok = false;
            break;
        }
        const uint64_t limit = static_cast<uint64_t>(archive_entry_size(entry));
        if (limit > kMaxFileBytes) {
            reason = "A file in this archive is too large to unpack.";
            ok = false;
            break;
        }
        uint64_t entry_bytes = 0;

        {
            const std::string key = collision_key(name);
            if (seen.count(key) != 0 || seen_folders.count(key) != 0) {
                reason = "This archive holds two files with the same name (" + name + ").";
                ok = false;
                break;
            }
            size_t slash = name.find('/');
            bool conflict = false;
            while (slash != std::string::npos) {
                const std::string folder_key = collision_key(name.substr(0, slash));
                if (seen.count(folder_key) != 0) {
                    conflict = true;
                    break;
                }
                seen_folders.insert(folder_key);
                slash = name.find('/', slash + 1);
            }
            if (conflict) {
                reason = "This archive holds a file and a folder with the same name (" + name + ").";
                ok = false;
                break;
            }
            seen.emplace(key, name);
        }

        const fs::path target = root / fs::path(name);
        if (!ensure_directories_under(root, target.parent_path(), &reason)) {
            ok = false;
            break;
        }

        // Never follow a link an earlier import may have left behind, and
        // never block on a FIFO or write to a device.
        ec.clear();
        const fs::file_status target_status = fs::symlink_status(target, ec);
        if (!ec && fs::is_symlink(target_status)) {
            fs::remove(target, ec);
            ec.clear();
        } else if (!ec && !fs::is_regular_file(target_status)) {
            reason = "Cannot write " + target.string() + ": it is not a regular file.";
            ok = false;
            break;
        }
        ec.clear();

        const int fd = open(target.string().c_str(),
            O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
        FILE* output = fd == -1 ? nullptr : fdopen(fd, "wb");
        if (output == nullptr) {
            if (fd != -1) {
                close(fd);
            }
            reason = "Cannot write " + target.string() + ". The device may be out of storage.";
            ok = false;
            break;
        }

        while (true) {
            const la_ssize_t read = archive_read_data(reader, block.data(), block.size());
            if (read == 0) {
                break;
            }
            if (read < 0) {
                reason = describe(reader, path);
                ok = false;
                break;
            }

            const size_t bytes = static_cast<size_t>(read);

            if (static_cast<uint64_t>(bytes) > limit - entry_bytes) {
                reason = "This archive unpacks to more than it says it does.";
                ok = false;
                break;
            }
            entry_bytes += static_cast<uint64_t>(bytes);

            if (std::fwrite(block.data(), 1, bytes, output) != bytes) {
                reason = "Cannot write " + target.string() + ". The device may be out of storage.";
                ok = false;
                break;
            }

            if (static_cast<uint64_t>(bytes) > kMaxTotalBytes - total) {
                reason = "This archive is too large.";
                ok = false;
                break;
            }
            total += static_cast<uint64_t>(bytes);

            if (progress != nullptr) {
                progress(context, static_cast<uint64_t>(bytes));
            }
        }

        if (ok && entry_bytes != limit) {
            reason = "This archive unpacks to less than it says it does.";
            ok = false;
        }

        bool finished = std::fflush(output) == 0;
        if (finished && fsync(fileno(output)) != 0) {
            finished = false;
        }
        if (std::fclose(output) != 0) {
            finished = false;
        }
        if (!finished && ok) {
            reason = "Cannot write " + target.string() + ". The device may be out of storage.";
            ok = false;
        }

        if (!ok) {
            std::remove(target.string().c_str());
            break;
        }
    }

    archive_read_free(reader);

    if (!ok) {
        if (error != nullptr) {
            *error = reason;
        }
        return false;
    }

    return true;
}

} // namespace

bool launcher_archive_open(const char* path, std::vector<LauncherArchiveEntry>* entries,
    std::string* error)
{
    try {
        return archive_open_impl(path, entries, error);
    } catch (...) {
        if (error != nullptr) {
            *error = "This archive cannot be read.";
        }
        return false;
    }
}

bool launcher_archive_extract(const char* path, const char* destination,
    LauncherArchiveProgress progress, void* context, std::string* error)
{
    try {
        return archive_extract_impl(path, destination, progress, context, error);
    } catch (...) {
        if (error != nullptr) {
            *error = "This archive cannot be unpacked.";
        }
        return false;
    }
}

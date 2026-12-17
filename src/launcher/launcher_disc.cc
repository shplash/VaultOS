#include "launcher/launcher_disc.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace {

const uint32_t kSectorSize = 2048;
const int kMaxDepth = 8;
const size_t kMaxFiles = 50000;
const uint64_t kMaxTotalBytes = 4ull * 1024ull * 1024ull * 1024ull;
const uint64_t kMaxDirectoryBytes = 16ull * 1024ull * 1024ull;
// Bounds on the walk itself, not just on what it finds: a crafted tree that
// branches without ever naming a file must not multiply pending work.
const size_t kMaxDirectories = 10000;
const size_t kMaxPendingDirectories = 10000;
const uint64_t kMaxTotalDirectoryBytes = 64ull * 1024ull * 1024ull;
const size_t kMaxDirectoryRecords = 200000;
const uint64_t kMaxCueBytes = 1024ull * 1024ull;

uint16_t read_le16(const unsigned char* data)
{
    return static_cast<uint16_t>(data[0] | (data[1] << 8));
}

uint32_t read_le32(const unsigned char* data)
{
    return static_cast<uint32_t>(data[0])
        | (static_cast<uint32_t>(data[1]) << 8)
        | (static_cast<uint32_t>(data[2]) << 16)
        | (static_cast<uint32_t>(data[3]) << 24);
}

std::string lower_ascii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string collision_key(const std::string& name)
{
    std::string key = lower_ascii(name);
    // Combining marks are dropped so a decomposed and a composed spelling
    // of one name collide, as they do on a normalising filesystem.
    std::string result;
    for (size_t index = 0; index < key.size();) {
        const unsigned char lead = static_cast<unsigned char>(key[index]);
        if (lead == 0xCC && index + 1 < key.size()
            && (static_cast<unsigned char>(key[index + 1]) & 0xC0) == 0x80) {
            index += 2; // U+0300..U+033F combining mark
            continue;
        }
        result += key[index++];
    }
    return result;
}

std::string trim(const std::string& value)
{
    size_t start = 0;
    size_t end = value.size();
    while (start < end && (value[start] == ' ' || value[start] == '\t' || value[start] == '\r')) {
        start++;
    }
    while (end > start && (value[end - 1] == ' ' || value[end - 1] == '\t' || value[end - 1] == '\r')) {
        end--;
    }
    return value.substr(start, end - start);
}

// A sector source: the file, how its sectors are laid out, and where the data
// track starts inside it.
struct Reader {
    fs::path path;
    std::ifstream file;
    uint64_t stride = kSectorSize;
    uint64_t data_offset = 0;
    uint64_t first_sector = 0;
    uint64_t sectors = 0;
};

bool read_bytes(std::ifstream& stream, uint64_t offset, void* data, size_t size)
{
    stream.clear();
    stream.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!stream) {
        return false;
    }
    stream.read(static_cast<char*>(data), static_cast<std::streamsize>(size));
    return stream.gcount() == static_cast<std::streamsize>(size);
}

bool read_block(Reader& reader, uint64_t lba, unsigned char* block)
{
    if (lba >= reader.sectors) {
        return false;
    }
    if (reader.stride == 0 || reader.first_sector > (UINT64_MAX - lba)) {
        return false;
    }
    const uint64_t sector = reader.first_sector + lba;
    if (sector > (UINT64_MAX - reader.data_offset) / reader.stride) {
        return false;
    }
    const uint64_t offset = sector * reader.stride + reader.data_offset;
    return read_bytes(reader.file, offset, block, kSectorSize);
}

bool open_at(Reader& reader, const fs::path& path, uint64_t stride, uint64_t data_offset,
    uint64_t first_sector, std::string& error)
{
    reader.file.open(path, std::ios::binary);
    if (!reader.file) {
        error = "Cannot open " + path.filename().string() + ".";
        return false;
    }

    reader.file.seekg(0, std::ios::end);
    const std::streamoff end = reader.file.tellg();
    if (end <= 0) {
        error = "This disc image is empty.";
        return false;
    }
    const uint64_t size = static_cast<uint64_t>(end);
    reader.file.clear();

    reader.path = path;
    reader.stride = stride;
    reader.data_offset = data_offset;
    reader.first_sector = first_sector;

    if (stride == 0 || data_offset + kSectorSize > stride
        || first_sector > size / stride || first_sector * stride >= size) {
        error = "The CUE sheet points past the end of its image.";
        return false;
    }

    reader.sectors = (size - first_sector * stride) / stride;
    if (reader.sectors == 0) {
        error = "This disc image holds no sectors.";
        return false;
    }

    return true;
}

bool has_sync(const unsigned char* data)
{
    if (data[0] != 0x00 || data[11] != 0x00) {
        return false;
    }
    for (int index = 1; index <= 10; index++) {
        if (data[index] != 0xFF) {
            return false;
        }
    }
    return true;
}

bool first_descriptor_at(std::ifstream& stream, uint64_t offset)
{
    unsigned char descriptor[6] = { 0 };
    if (!read_bytes(stream, offset, descriptor, sizeof(descriptor))) {
        return false;
    }
    return std::memcmp(descriptor + 1, "CD001", 5) == 0;
}

// A plain ISO keeps its sectors whole; a raw track puts 16 or 24 bytes of sync,
// header and subheader in front of each one.
bool open_raw(const fs::path& path, Reader& reader, std::string& error)
{
    std::ifstream probe(path, std::ios::binary);
    if (!probe) {
        error = "Cannot open " + path.filename().string() + ".";
        return false;
    }

    probe.seekg(0, std::ios::end);
    if (probe.tellg() <= 0) {
        error = "This disc image is empty.";
        return false;
    }
    probe.clear();

    unsigned char header[16] = { 0 };
    const bool raw_sector = read_bytes(probe, 0, header, sizeof(header)) && has_sync(header);

    if (!raw_sector) {
        if (first_descriptor_at(probe, 0x8000)) {
            return open_at(reader, path, kSectorSize, 0, 0, error);
        }
        error = "This image has no ISO 9660 filesystem.";
        return false;
    }

    const uint64_t base = 16ull * 2352ull;
    for (uint64_t offset : { uint64_t(16), uint64_t(24) }) {
        if (first_descriptor_at(probe, base + offset)) {
            return open_at(reader, path, 2352, offset, 0, error);
        }
    }

    error = "This image has no ISO 9660 filesystem.";
    return false;
}

std::string quoted_name(const std::string& line)
{
    const size_t first = line.find('"');
    if (first == std::string::npos) {
        return std::string();
    }
    const size_t second = line.find('"', first + 1);
    if (second == std::string::npos) {
        return std::string();
    }
    return line.substr(first + 1, second - first - 1);
}

// A strict mm:ss:ff time: digits only, seconds and frames in range, nothing
// after it. A loose parse would silently read the wrong track offset.
bool msf_to_sector(const std::string& value, uint64_t& sector)
{
    const size_t first = value.find(':');
    const size_t second = first == std::string::npos
        ? std::string::npos : value.find(':', first + 1);
    if (first == std::string::npos || second == std::string::npos
        || value.find(':', second + 1) != std::string::npos) {
        return false;
    }
    auto field = [&value](size_t start, size_t end, unsigned maximum, unsigned& out) {
        if (end <= start || end - start > 4) {
            return false;
        }
        unsigned number = 0;
        for (size_t index = start; index < end; index++) {
            if (value[index] < '0' || value[index] > '9') {
                return false;
            }
            number = number * 10 + static_cast<unsigned>(value[index] - '0');
        }
        if (number > maximum) {
            return false;
        }
        out = number;
        return true;
    };
    unsigned minutes = 0;
    unsigned seconds = 0;
    unsigned frames = 0;
    if (!field(0, first, 9999, minutes)
        || !field(first + 1, second, 59, seconds)
        || !field(second + 1, value.size(), 74, frames)) {
        return false;
    }
    sector = (static_cast<uint64_t>(minutes) * 60 + seconds) * 75 + frames;
    return true;
}

// How the data of a track is laid out in the file, per its CUE mode.
bool track_layout(const std::string& mode, uint64_t& stride, uint64_t& data_offset)
{
    if (mode == "MODE1/2048") {
        stride = 2048;
        data_offset = 0;
        return true;
    }
    if (mode == "MODE1/2352") {
        stride = 2352;
        data_offset = 16;
        return true;
    }
    if (mode == "MODE2/2352") {
        stride = 2352;
        data_offset = 24;
        return true;
    }
    return false;
}

// The CUE names the tracks: every data track is a candidate, and the first
// one that actually carries an ISO 9660 filesystem is the one read, so a
// mixed-mode disc's audio tracks and a data track with no filesystem are
// stepped over rather than trusted.
bool open_cue(const fs::path& path, Reader& reader, std::string& error)
{
    std::ifstream sheet(path, std::ios::binary);
    if (!sheet) {
        error = "Cannot open " + path.filename().string() + ".";
        return false;
    }

    sheet.seekg(0, std::ios::end);
    const std::streamoff end = sheet.tellg();
    if (end <= 0 || static_cast<uint64_t>(end) > kMaxCueBytes) {
        error = "This CUE sheet is empty or too large.";
        return false;
    }
    sheet.seekg(0);

    const std::string text((std::istreambuf_iterator<char>(sheet)), std::istreambuf_iterator<char>());
    if (sheet.bad()) {
        error = "Cannot read " + path.filename().string() + ".";
        return false;
    }

    struct Candidate {
        std::string file;
        uint64_t stride = 0;
        uint64_t data_offset = 0;
        uint64_t sector = 0;
    };
    std::vector<Candidate> candidates;

    std::string current_file;
    std::string current_mode;
    bool have_track = false;

    size_t position = 0;
    while (position < text.size()) {
        const size_t line_end = text.find('\n', position);
        const std::string line = trim(text.substr(position,
            line_end == std::string::npos ? std::string::npos : line_end - position));
        position = line_end == std::string::npos ? text.size() : line_end + 1;

        std::string upper = line;
        std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) {
            return static_cast<char>(std::toupper(c));
        });

        if (upper.rfind("FILE ", 0) == 0 || upper.rfind("FILE\t", 0) == 0) {
            current_file = quoted_name(line);
            have_track = false;
        } else if (upper.rfind("TRACK ", 0) == 0) {
            const size_t space = upper.find_last_of(" \t");
            current_mode = space == std::string::npos ? std::string() : trim(upper.substr(space + 1));
            have_track = true;
        } else if (upper.rfind("INDEX 01", 0) == 0
            && (upper.size() == 8 || upper[8] == ' ' || upper[8] == '\t')) {
            uint64_t candidate_stride = 0;
            uint64_t candidate_offset = 0;
            if (!have_track || !track_layout(current_mode, candidate_stride, candidate_offset)) {
                continue; // an audio track, or a layout this reader cannot use
            }
            if (current_file.empty()) {
                error = "This CUE sheet names a track before any file.";
                return false;
            }
            uint64_t sector = 0;
            if (!msf_to_sector(trim(upper.substr(8)), sector)) {
                error = "This CUE sheet has a track time that cannot be read.";
                return false;
            }
            if (candidates.size() < 32) {
                candidates.push_back({ current_file, candidate_stride, candidate_offset, sector });
            }
        }
    }

    if (candidates.empty()) {
        error = "This CUE sheet names no data track the launcher can read.";
        return false;
    }

    std::string last_error;
    for (const Candidate& candidate : candidates) {
        // The image has to sit beside the sheet: a name that leaves that
        // folder, by component, is not trusted. A file merely containing
        // ".." in its name is fine.
        const std::string& data_file = candidate.file;
        bool escapes = data_file.empty() || data_file[0] == '/' || data_file[0] == '\\'
            || (data_file.size() >= 2 && data_file[1] == ':');
        size_t start = 0;
        while (!escapes && start <= data_file.size()) {
            const size_t slash = data_file.find_first_of("/\\", start);
            const std::string part = slash == std::string::npos
                ? data_file.substr(start) : data_file.substr(start, slash - start);
            if (part == ".." || part.empty()) {
                escapes = true;
                break;
            }
            if (slash == std::string::npos) {
                break;
            }
            start = slash + 1;
        }
        if (escapes) {
            error = "The CUE sheet points outside its folder.";
            return false;
        }

        Reader probe;
        std::string probe_error;
        if (!open_at(probe, path.parent_path() / fs::path(data_file), candidate.stride,
                candidate.data_offset, candidate.sector, probe_error)) {
            last_error = probe_error;
            continue;
        }
        std::vector<unsigned char> block(kSectorSize);
        const bool filesystem = read_block(probe, 16, block.data())
            && std::memcmp(block.data() + 1, "CD001", 5) == 0;
        if (!filesystem) {
            probe.file.close();
            last_error = "This disc image has no ISO 9660 filesystem.";
            continue;
        }
        reader.path = probe.path;
        reader.stride = probe.stride;
        reader.data_offset = probe.data_offset;
        reader.first_sector = probe.first_sector;
        reader.sectors = probe.sectors;
        reader.file = std::move(probe.file);
        return true;
    }

    error = last_error.empty() ? "This CUE sheet names no data track the launcher can read."
                               : last_error;
    return false;
}

struct Record {
    std::string name;
    uint32_t lba = 0;
    uint32_t size = 0;
    bool directory = false;
    bool multi_extent = false;
};

void append_utf8(std::string& out, uint32_t code)
{
    if (code < 0x80) {
        out += static_cast<char>(code);
    } else if (code < 0x800) {
        out += static_cast<char>(0xC0 | (code >> 6));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
        out += static_cast<char>(0xE0 | ((code >> 12) & 0x0F));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | ((code >> 18) & 0x07));
        out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    }
}

std::string joliet_name(const unsigned char* data, size_t length)
{
    if (length % 2 != 0) {
        return std::string();
    }
    std::string name;
    for (size_t index = 0; index + 1 < length; index += 2) {
        uint32_t code = (static_cast<uint32_t>(data[index]) << 8) | data[index + 1];
        if (code == 0) {
            break;
        }
        if (code >= 0xD800 && code <= 0xDBFF) {
            // A surrogate pair is one character, not two CESU-8 halves.
            if (index + 3 >= length) {
                return std::string();
            }
            const uint32_t low = (static_cast<uint32_t>(data[index + 2]) << 8) | data[index + 3];
            if (low < 0xDC00 || low > 0xDFFF) {
                return std::string();
            }
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
            index += 2;
        } else if (code >= 0xDC00 && code <= 0xDFFF) {
            return std::string();
        }
        if (code < 0x20 || code == 0x7F || code == '/' || code == '\\') {
            return std::string();
        }
        append_utf8(name, code);
    }
    return name;
}

std::string iso_name(const unsigned char* data, size_t length)
{
    std::string name;
    for (size_t index = 0; index < length; index++) {
        const unsigned char character = data[index];
        if (character < 0x20 || character == 0x7F || character == '/' || character == '\\') {
            return std::string();
        }
        if (character < 0x80) {
            name += static_cast<char>(character);
        } else {
            name += static_cast<char>(0xC0 | (character >> 6));
            name += static_cast<char>(0x80 | (character & 0x3F));
        }
    }
    return name;
}

// A name is one path part, never a path. A separator, a dot part or a control
// character would let a disc image name a file outside the folder it is
// installed into, so such a name is not one the launcher follows.
bool safe_component(const std::string& name)
{
    if (name.empty() || name == "." || name == "..") {
        return false;
    }

    for (char character : name) {
        const unsigned char value = static_cast<unsigned char>(character);
        if (value < 0x20 || value == 0x7F || character == '/' || character == '\\') {
            return false;
        }
    }

    return true;
}

bool parse_record(const unsigned char* data, size_t length, bool joliet, Record& record)
{
    if (length < 34) {
        return false;
    }

    const size_t name_length = data[32];
    if (name_length == 0 || 33 + name_length > length) {
        return false;
    }

    record.lba = read_le32(data + 2);
    record.size = read_le32(data + 10);
    record.directory = (data[25] & 0x02) != 0;
    record.multi_extent = (data[25] & 0x80) != 0;

    const unsigned char* name = data + 33;
    if (name_length == 1 && (name[0] == 0x00 || name[0] == 0x01)) {
        record.name.clear();
        return true;
    }

    record.name = joliet ? joliet_name(name, name_length) : iso_name(name, name_length);
    if (record.name.empty()) {
        return false;
    }

    // An ISO version suffix is `;` followed by digits at the very end. A
    // semicolon that is part of a Joliet name is kept.
    const size_t version = record.name.find_last_of(';');
    if (version != std::string::npos && version + 1 < record.name.size()
        && std::all_of(record.name.begin() + static_cast<long>(version) + 1,
               record.name.end(),
               [](unsigned char c) { return c >= '0' && c <= '9'; })) {
        record.name.erase(version);
    }
    if (record.name.size() > 255) {
        return false;
    }
    return safe_component(record.name);
}

struct Pending {
    uint64_t lba = 0;
    uint32_t size = 0;
    std::string prefix;
    int depth = 0;
};

// Reads the folder tree one listing at a time, sector by sector, and never the
// whole image: a game disc is a few hundred megabytes. The walk itself is
// bounded (directories, pending queue, total directory bytes and records,
// repeated extents), so a crafted tree cannot multiply work before the file
// limits are reached.
bool walk(Reader& reader, bool joliet, const Pending& root, std::vector<LauncherDiscFile>* files,
    std::string& error)
{
    std::vector<Pending> pending;
    pending.push_back(root);

    uint64_t total = 0;
    uint64_t directory_bytes = 0;
    size_t directories = 0;
    size_t records = 0;
    std::set<std::pair<uint64_t, uint32_t>> visited;
    std::unordered_map<std::string, std::string> seen_files;
    std::unordered_set<std::string> seen_folders;
    std::vector<unsigned char> block(kSectorSize);

    while (!pending.empty()) {
        const Pending item = pending.back();
        pending.pop_back();

        if (++directories > kMaxDirectories) {
            error = "This image holds too many folders.";
            return false;
        }
        if (item.size > kMaxDirectoryBytes) {
            error = "A folder in this image is too large to read.";
            return false;
        }
        directory_bytes += item.size;
        if (directory_bytes > kMaxTotalDirectoryBytes) {
            error = "This image's folder listings are too large to read.";
            return false;
        }
        if (!visited.insert({ item.lba, item.size }).second) {
            error = "This image's folders point in a circle.";
            return false;
        }
        const uint64_t sectors = (static_cast<uint64_t>(item.size) + kSectorSize - 1) / kSectorSize;
        if (item.lba > reader.sectors || sectors > reader.sectors - item.lba) {
            error = "The disc image ends before its folder listing does.";
            return false;
        }

        for (uint64_t index = 0; index < sectors; index++) {
            if (!read_block(reader, item.lba + index, block.data())) {
                error = "The disc image ends before its folder listing does.";
                return false;
            }

            size_t cursor = 0;
            while (cursor + 34 <= kSectorSize) {
                const size_t length = block[cursor];
                if (length == 0) {
                    break;
                }
                if (length < 34 || cursor + length > kSectorSize) {
                    error = "A folder listing in this image is damaged.";
                    return false;
                }
                if (++records > kMaxDirectoryRecords) {
                    error = "This image's folder listings are too large to read.";
                    return false;
                }

                Record record;
                if (parse_record(block.data() + cursor, length, joliet, record) && !record.name.empty()) {
                    if (record.multi_extent) {
                        error = "This image splits a file into parts, which is not supported.";
                        return false;
                    }

                    const std::string full_name = item.prefix + record.name;
                    if (full_name.size() > 1024) {
                        error = "A name in this image is too long to read.";
                        return false;
                    }

                    if (record.directory) {
                        if (item.depth + 1 > kMaxDepth) {
                            error = "This image nests folders too deeply.";
                            return false;
                        }
                        if (pending.size() >= kMaxPendingDirectories) {
                            error = "This image holds too many folders.";
                            return false;
                        }
                        if (!seen_folders.insert(collision_key(full_name)).second
                            || seen_files.count(collision_key(full_name)) != 0) {
                            error = "This image holds two folders with the same name.";
                            return false;
                        }
                        pending.push_back({ record.lba, record.size, full_name + "/",
                            item.depth + 1 });
                    } else {
                        if (files->size() >= kMaxFiles) {
                            error = "This image holds too many files.";
                            return false;
                        }
                        const uint64_t file_sectors =
                            (static_cast<uint64_t>(record.size) + kSectorSize - 1) / kSectorSize;
                        if (record.lba > reader.sectors
                            || file_sectors > reader.sectors - record.lba) {
                            error = "The disc image ends before " + full_name + " does.";
                            return false;
                        }
                        if (seen_files.count(collision_key(full_name)) != 0
                            || seen_folders.count(collision_key(full_name)) != 0) {
                            error = "This image holds two files with the same name.";
                            return false;
                        }
                        seen_files.emplace(collision_key(full_name), full_name);
                        total += record.size;
                        if (total > kMaxTotalBytes) {
                            error = "This image is too large.";
                            return false;
                        }
                        files->push_back({ full_name, record.lba, record.size });
                    }
                }

                cursor += length;
            }
        }
    }

    return true;
}

} // namespace

namespace {
bool disc_open_impl(const char* path, LauncherDiscImage* image,
    std::vector<LauncherDiscFile>* files, std::string* error)
{
    if (error != nullptr) {
        error->clear();
    }

    if (path == nullptr || path[0] == '\0' || image == nullptr || files == nullptr) {
        if (error != nullptr) {
            *error = "No disc image was given.";
        }
        return false;
    }

    files->clear();

    const fs::path image_path(path);
    std::string reason;
    Reader reader;

    if (lower_ascii(image_path.extension().string()) == ".cue") {
        if (!open_cue(image_path, reader, reason)) {
            if (error != nullptr) {
                *error = reason;
            }
            return false;
        }
    } else if (!open_raw(image_path, reader, reason)) {
        if (error != nullptr) {
            *error = reason;
        }
        return false;
    }

    // The descriptors start at sector 16: the primary one names the root, and the
    // Joliet one repeats it with the disc's own long file names.
    bool have_primary = false;
    bool have_joliet = false;
    Pending primary_root;
    Pending joliet_root;

    std::vector<unsigned char> block(kSectorSize);
    for (uint32_t lba = 16; lba < 16 + 32; lba++) {
        if (!read_block(reader, lba, block.data())) {
            break;
        }

        if (std::memcmp(block.data() + 1, "CD001", 5) != 0 || block[6] != 1) {
            break;
        }

        const unsigned char type = block[0];
        if (type == 255) {
            break;
        }

        Record root;
        if (type == 1 && !have_primary) {
            // A primary descriptor with its own block size is unusable, but
            // a Joliet descriptor beside it may still describe the disc.
            if (read_le16(block.data() + 128) == kSectorSize
                && parse_record(block.data() + 156, 34, false, root) && root.directory) {
                have_primary = true;
                primary_root.lba = root.lba;
                primary_root.size = root.size;
            }
        } else if (type == 2 && !have_joliet) {
            const bool escape = std::memcmp(block.data() + 88, "%/@", 3) == 0
                || std::memcmp(block.data() + 88, "%/C", 3) == 0
                || std::memcmp(block.data() + 88, "%/E", 3) == 0;
            if (escape && parse_record(block.data() + 156, 34, true, root) && root.directory) {
                have_joliet = true;
                joliet_root.lba = root.lba;
                joliet_root.size = root.size;
            }
        }
    }

    if (!have_primary && !have_joliet) {
        if (error != nullptr) {
            *error = "This image has no ISO 9660 filesystem.";
        }
        reader.file.close();
        return false;
    }

    const bool joliet = have_joliet;
    if (!walk(reader, joliet, joliet ? joliet_root : primary_root, files, reason)) {
        if (error != nullptr) {
            *error = reason;
        }
        reader.file.close();
        return false;
    }

    if (files->empty()) {
        if (error != nullptr) {
            *error = "This image holds no files the launcher can read.";
        }
        reader.file.close();
        return false;
    }

    image->path = reader.path.string();
    image->stride = reader.stride;
    image->data_offset = reader.data_offset;
    image->first_sector = reader.first_sector;
    image->sectors = reader.sectors;

    reader.file.close();
    return true;
}

} // namespace

bool launcher_disc_open(const char* path, LauncherDiscImage* image,
    std::vector<LauncherDiscFile>* files, std::string* error)
{
    try {
        return disc_open_impl(path, image, files, error);
    } catch (...) {
        if (error != nullptr) {
            *error = "This disc image cannot be read.";
        }
        return false;
    }
}

namespace {

// Creates the folders between `root` and `target`, refusing a symlinked
// folder below the root rather than writing through it.
bool ensure_directories_under(const fs::path& root, const fs::path& target, std::string* error)
{
    const fs::path relative = target.lexically_relative(root);
    if (relative.empty() || relative == ".") {
        return true;
    }
    if (*relative.begin() == "..") {
        if (error != nullptr) {
            *error = "Cannot write outside " + root.string() + ".";
        }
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
                if (error != nullptr) {
                    *error = "Cannot write through " + current.string()
                        + ": it is not a folder.";
                }
                return false;
            }
            continue;
        }
        ec.clear();
        if (!fs::create_directory(current, ec) && ec) {
            if (error != nullptr) {
                *error = "Cannot create " + current.string() + ": " + ec.message();
            }
            return false;
        }
    }
    return true;
}

bool disc_extract_impl(const LauncherDiscImage& image, const LauncherDiscFile& file,
    const char* destination, const char* root, LauncherDiscProgress progress, void* context,
    std::string* error)
{
    if (destination == nullptr || destination[0] == '\0') {
        if (error != nullptr) {
            *error = "No place to write " + file.name + ".";
        }
        return false;
    }
    if (file.size > kMaxTotalBytes) {
        if (error != nullptr) {
            *error = file.name + " is too large to unpack.";
        }
        return false;
    }

    Reader reader;
    std::string reason;
    if (!open_at(reader, fs::path(image.path), image.stride, image.data_offset,
            image.first_sector, reason)) {
        if (error != nullptr) {
            *error = reason;
        }
        return false;
    }
    if (reader.sectors != image.sectors && image.sectors != 0) {
        // The image changed since it was listed; its extents no longer mean
        // what the listing said.
        if (error != nullptr) {
            *error = "The disc image changed while it was being read.";
        }
        reader.file.close();
        return false;
    }

    const fs::path target(destination);
    std::error_code ec;
    if (root != nullptr && root[0] != '\0') {
        if (!ensure_directories_under(fs::path(root), target.parent_path(), error)) {
            reader.file.close();
            return false;
        }
    } else {
        fs::create_directories(target.parent_path(), ec);
        if (ec) {
            if (error != nullptr) {
                *error = "Cannot create " + target.parent_path().string() + ": " + ec.message();
            }
            reader.file.close();
            return false;
        }
    }

    // Never follow a link that may have been left behind by an earlier
    // install, and never block on a FIFO or write to a device.
    const fs::file_status target_status = fs::symlink_status(target, ec);
    if (!ec && fs::is_symlink(target_status)) {
        fs::remove(target, ec);
        ec.clear();
    } else if (!ec && !fs::is_regular_file(target_status)) {
        if (error != nullptr) {
            *error = "Cannot write " + target.string() + ": it is not a regular file.";
        }
        reader.file.close();
        return false;
    }
    ec.clear();

    const int fd = open(destination, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
    FILE* output = fd == -1 ? nullptr : fdopen(fd, "wb");
    if (output == nullptr) {
        if (fd != -1) {
            close(fd);
        }
        if (error != nullptr) {
            *error = "Cannot write " + target.string() + ". The device may be out of storage.";
        }
        reader.file.close();
        return false;
    }

    bool ok = true;
    uint64_t remaining = file.size;
    uint64_t lba = file.sector;

    std::vector<unsigned char> block(kSectorSize);
    while (remaining > 0) {
        if (!read_block(reader, lba, block.data())) {
            if (error != nullptr) {
                *error = "The disc image ends before " + file.name + " does.";
            }
            ok = false;
            break;
        }

        const size_t chunk = static_cast<size_t>(std::min<uint64_t>(remaining, kSectorSize));
        if (std::fwrite(block.data(), 1, chunk, output) != chunk) {
            if (error != nullptr) {
                *error = "Cannot write " + target.string() + ". The device may be out of storage.";
            }
            ok = false;
            break;
        }

        if (progress != nullptr) {
            progress(context, chunk);
        }

        remaining -= chunk;
        lba++;
    }

    bool finished = std::fflush(output) == 0;
    if (finished && fsync(fileno(output)) != 0) {
        finished = false;
    }
    if (std::fclose(output) != 0) {
        finished = false;
    }
    if (!finished && ok) {
        if (error != nullptr) {
            *error = "Cannot write " + target.string() + ". The device may be out of storage.";
        }
        ok = false;
    }

    reader.file.close();

    if (!ok) {
        std::remove(destination);
    }

    return ok;
}

} // namespace

bool launcher_disc_extract(const LauncherDiscImage& image, const LauncherDiscFile& file,
    const char* destination, LauncherDiscProgress progress, void* context, std::string* error)
{
    try {
        return disc_extract_impl(image, file, destination, nullptr, progress, context, error);
    } catch (...) {
        if (error != nullptr) {
            *error = "Cannot write " + file.name + ".";
        }
        return false;
    }
}

bool launcher_disc_extract_under(const LauncherDiscImage& image, const LauncherDiscFile& file,
    const char* destination, const char* root, LauncherDiscProgress progress, void* context,
    std::string* error)
{
    try {
        return disc_extract_impl(image, file, destination, root, progress, context, error);
    } catch (...) {
        if (error != nullptr) {
            *error = "Cannot write " + file.name + ".";
        }
        return false;
    }
}

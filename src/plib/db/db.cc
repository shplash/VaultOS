#include "plib/db/db.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dirent.h>
#endif

#include <fpattern/fpattern.h>

#include "platform_compat.h"
#include "plib/assoc/assoc.h"
#include "plib/db/lzss.h"

namespace fallout {

#define DB_DATABASE_LIST_CAPACITY 10
#define DB_DATABASE_FILE_LIST_CAPACITY 32
#define DB_HASH_TABLE_SIZE 4096

#if defined(_WIN32)
#define PATH_SEP '\\'
#else
#define PATH_SEP '/'
#endif

typedef struct DB_FILE {
    DB_DATABASE* database;
    unsigned int flags;
    int field_8;
    union {
        int field_C;
        FILE* uncompressed_file_stream;
    };
    int field_10;
    int field_14;
    int field_18;
    unsigned char* field_1C;
    unsigned char* field_20;
    // Valid bytes in field_1C (type 16: whole entry; type 64: current chunk).
    int buffer_length;
    // Type 64: total compressed size from dir_entry (0 = unknown) and how
    // much of it has not been consumed yet (-1 = unknown).
    int compressed_length;
    int compressed_remaining;
} DB_FILE;

typedef struct DB_DATABASE {
    char* datafile;
    FILE* stream;
    char* datafile_path;
    char* patches_path;
    unsigned char should_free_patches_path;
    assoc_array root;
    assoc_array* entries;
    int files_length;
    DB_FILE files[DB_DATABASE_FILE_LIST_CAPACITY];
    unsigned char* hash_table;
} DB_DATABASE;

typedef struct DB_FIND_DATA {
#if defined(_WIN32)
    HANDLE hFind;
    WIN32_FIND_DATAA ffd;
#else
    DIR* dir;
    struct dirent* entry;
    char path[COMPAT_MAX_PATH];
#endif
} DB_FIND_DATA;

static int db_read_long(FILE* stream, int* value_ptr);
static int db_write_long(FILE* stream, int value);
static int db_assoc_load_dir_entry(FILE* stream, void* buffer, size_t size, int flags);
static int db_assoc_save_dir_entry(FILE* stream, void* buffer, size_t size, int flags);
static int db_assoc_load_db_dir_entry(DB_FILE* stream, void* buffer, size_t size, int flags);
static int db_assoc_save_db_dir_entry(DB_FILE* stream, void* buffer, size_t size, int flags);
static int db_create_database(DB_DATABASE** database_ptr);
static int db_destroy_database(DB_DATABASE** database_ptr);
static int db_init_database(DB_DATABASE* database, const char* datafile, const char* datafile_path);
static void db_exit_database(DB_DATABASE* database);
static int db_init_patches(DB_DATABASE* database, const char* path);
static void db_exit_patches(DB_DATABASE* database);
static int db_init_hash_table(DB_DATABASE* database);
static int db_reset_hash_table(DB_DATABASE* database);
static int db_fill_hash_table(DB_DATABASE* database, const char* path);
static int db_fill_hash_table_depth(DB_DATABASE* database, const char* path, int depth);
static int db_add_hash_entry_to_database(DB_DATABASE* database, const char* path, int sep);
static int db_set_hash_value(DB_DATABASE* database, unsigned int key, unsigned char enabled);
static int db_get_hash_value(DB_DATABASE* database, const char* path, int sep, int* value_ptr);
static int db_hash_string_to_key(const char* path, int sep, unsigned int* key_ptr);
static void db_exit_hash_table(DB_DATABASE* database);
static DB_FILE* db_add_fp_rec(FILE* stream, unsigned char* a2, int a3, int flags, int compressed_length);
static int db_delete_fp_rec(DB_FILE* stream);
static int db_find_empty_position(int* position_ptr);
static int db_find_dir_entry(char* path, dir_entry* de);
static int db_findfirst(const char* path, DB_FIND_DATA* find_data);
static int db_findnext(DB_FIND_DATA* find_data);
static int db_findclose(DB_FIND_DATA* find_data);
static void* internal_malloc(size_t size);
static char* internal_strdup(const char* string);
static void internal_free(void* ptr);
static void* db_default_malloc(size_t size);
static char* db_default_strdup(const char* string);
static void db_default_free(void* ptr);
static bool db_preload_buffer(DB_FILE* stream);
static int fread_short(FILE* stream, unsigned short* s);

static inline bool fileFindIsDirectory(DB_FIND_DATA* find_data);
static inline char* fileFindGetName(DB_FIND_DATA* find_data);

// 0x4FE058
static char empty_patches_path[] = "";

// 0x539D34
static DB_DATABASE* current_database = NULL;

// 0x539D38
static bool db_used_malloc = false;

// 0x539D3C
static db_malloc_func* db_malloc = db_default_malloc;

// 0x539D40
static db_strdup_func* db_strdup = db_default_strdup;

// 0x539D44
static db_free_func* db_free = db_default_free;

// 0x539D48
static bool hash_is_on = false;

// NOTE: Original type is `unsigned long`.
//
// 0x539D4C
static size_t read_count = 0;

// NOTE: Original type is `unsigned long`.
//
// 0x539D50
static size_t read_threshold = 16384;

// 0x539D54
static db_read_callback* read_callback = NULL;

// 0x6713C8
static DB_DATABASE* database_list[DB_DATABASE_LIST_CAPACITY];


// --- Bounded path / entry validation helpers -------------------------------
// Archive-relative names must not escape the patch/data directories via a
// ".." component. Names starting with '@' are an explicit trusted-caller
// absolute path (see db_fopen) and are only length-checked.
static bool db_path_has_parent_component(const char* path)
{
    const char* p = path;
    while (*p != '\0') {
        const char* sep = p;
        while (*sep != '\0' && *sep != '\\' && *sep != '/') {
            sep++;
        }
        if (sep - p == 2 && p[0] == '.' && p[1] == '.') {
            return true;
        }
        p = *sep != '\0' ? sep + 1 : sep;
    }
    return false;
}

static bool db_copy_path(char* dest, size_t destSize, const char* src)
{
    if (dest == NULL || src == NULL || destSize == 0) {
        return false;
    }
    size_t len = strlen(src);
    if (len >= destSize) {
        return false;
    }
    memcpy(dest, src, len + 1);
    return true;
}

static bool db_join_path(char* dest, size_t destSize, const char* prefix, const char* name)
{
    if (dest == NULL || prefix == NULL || name == NULL || destSize == 0) {
        return false;
    }
    size_t prefixLen = strlen(prefix);
    size_t nameLen = strlen(name);
    if (prefixLen + nameLen >= destSize) {
        return false;
    }
    memcpy(dest, prefix, prefixLen);
    memcpy(dest + prefixLen, name, nameLen + 1);
    return true;
}

// Validates a dir_entry against the archive size (fileSize < 0 = unknown).
// Types: 0/16 = whole-entry LZSS, 32 = raw, 64 = chunked. field_C is the
// compressed (packed) size. Anything else is rejected rather than falling
// through with an unfilled caller buffer.
static bool db_validate_dir_entry(const dir_entry* de, long fileSize)
{
    if (de == NULL || de->flags < 0 || de->offset < 0 || de->length < 0 || de->field_C < 0) {
        return false;
    }
    int type = de->flags & 0xF0;
    if (type != 0 && type != 16 && type != 32 && type != 64) {
        return false;
    }
    if (fileSize >= 0 && de->offset > fileSize) {
        return false;
    }
    if (type == 32) {
        if (fileSize >= 0 && (long)de->length > fileSize - de->offset) {
            return false;
        }
        return true;
    }
    if (de->length > 0 && type == 16 && de->field_C == 0) {
        return false;
    }
    if (de->field_C > 0) {
        if (fileSize >= 0 && (long)de->field_C > fileSize - de->offset) {
            return false;
        }
        // LZSS expands at most 18 bytes per 2 input bytes (less with flag
        // bytes and chunk headers); 9x is a safe upper bound.
        if ((long)de->length > 9L * (long)de->field_C) {
            return false;
        }
    }
    return true;
}

static long db_archive_size(DB_DATABASE* database)
{
    if (database == NULL || database->stream == NULL) {
        return -1;
    }
    return getFileSize(database->stream);
}

// Reads up to [total] bytes invoking the read callback per threshold.
// Returns bytes actually read; zero-progress (EOF) stops instead of spinning.
static size_t db_read_with_callback(FILE* stream, unsigned char* buf, size_t total)
{
    size_t done = 0;
    while (done < total) {
        size_t chunk = total - done;
        if (read_callback != NULL && read_threshold > 0) {
            size_t untilCallback = read_count >= read_threshold ? 1 : read_threshold - read_count;
            if (chunk > untilCallback) {
                chunk = untilCallback;
            }
        }
        size_t bytesRead = fread(buf + done, 1, chunk, stream);
        if (bytesRead == 0) {
            break;
        }
        done += bytesRead;
        if (read_callback != NULL && read_threshold > 0) {
            read_count += bytesRead;
            if (read_count >= read_threshold) {
                read_count = 0;
                read_callback();
            }
        }
    }
    return done;
}

static void db_note_read(size_t bytes)
{
    if (read_callback != NULL && read_threshold > 0) {
        read_count += bytes;
        while (read_count >= read_threshold) {
            read_count -= read_threshold;
            read_callback();
        }
    }
}

static bool db_stream_is_open(DB_FILE* stream)
{
    return stream != NULL && stream->field_8 == 1 && stream->database != NULL;
}

// 0x4AEE90
DB_DATABASE* db_init(const char* datafile, const char* datafile_path, const char* patches_path, int show_cursor)
{
    DB_DATABASE* database;

    if (db_create_database(&database) != 0) {
        return INVALID_DATABASE_HANDLE;
    }

    if (db_init_database(database, datafile, datafile_path) != 0) {
        db_close(database);
        return INVALID_DATABASE_HANDLE;
    }

    if (db_init_patches(database, patches_path) != 0) {
        db_close(database);
        return INVALID_DATABASE_HANDLE;
    }

    if (current_database == NULL) {
        current_database = database;
    }

    if (hash_is_on) {
        if (db_init_hash_table(database) != 0) {
            database->hash_table = NULL;
        }
    }

    return database;
}

// 0x4AEF10
int db_select(DB_DATABASE* db_handle)
{
    int index;

    if (db_handle == NULL || db_handle == INVALID_DATABASE_HANDLE) {
        return -1;
    }

    for (index = 0; index < DB_DATABASE_LIST_CAPACITY; index++) {
        if (database_list[index] == db_handle) {
            current_database = database_list[index];
            return 0;
        }
    }

    return -1;
}

// 0x4AEF54
DB_DATABASE* db_current()
{
    if (current_database != NULL) {
        return current_database;
    }

    return INVALID_DATABASE_HANDLE;
}

// 0x4AEF6C
int db_total()
{
    int index;
    int count;

    count = 0;
    for (index = 0; index < DB_DATABASE_LIST_CAPACITY; index++) {
        if (database_list[index] != NULL) {
            count++;
        }
    }

    return count;
}

// 0x4AEF88
int db_close(DB_DATABASE* db_handle)
{
    int index;

    if (db_handle == NULL || db_handle == INVALID_DATABASE_HANDLE) {
        return -1;
    }

    for (index = 0; index < DB_DATABASE_LIST_CAPACITY; index++) {
        if (database_list[index] == (DB_DATABASE*)db_handle) {
            if (database_list[index] == current_database) {
                current_database = NULL;
            }

            // Close any DB_FILEs still open on this database so they do not
            // dangle into the freed DB_DATABASE.
            for (int fileIndex = 0; fileIndex < DB_DATABASE_FILE_LIST_CAPACITY; fileIndex++) {
                DB_FILE* file = &(database_list[index]->files[fileIndex]);
                if (file->field_8 == 1) {
                    db_delete_fp_rec(file);
                }
            }

            db_exit_database(database_list[index]);
            db_exit_patches(database_list[index]);
            db_exit_hash_table(database_list[index]);
            db_destroy_database(&(database_list[index]));

            return 0;
        }
    }

    return -1;
}

// 0x4AF048
void db_exit()
{
    int index;

    for (index = 0; index < DB_DATABASE_LIST_CAPACITY; index++) {
        if (database_list[index] != NULL) {
            db_close(database_list[index]);
        }
    }
}


// 0x4AF068
int db_dir_entry(const char* name, dir_entry* de)
{
    char path[COMPAT_MAX_PATH];
    bool usePrefix;
    int value;
    FILE* stream;

    if (current_database == NULL || name == NULL || de == NULL || name[0] == '\0') {
        return -1;
    }

    usePrefix = true;
    if (name[0] == '@') {
        if (!db_copy_path(path, sizeof(path), name + 1)) return -1;
        usePrefix = false;
    } else if (db_path_has_parent_component(name)) {
        return -1;
    }

    if (current_database->patches_path != NULL) {
        stream = NULL;
        bool tryOpen = false;
        if (usePrefix && !db_join_path(path, sizeof(path), current_database->patches_path, name)) return -1;
        compat_windows_path_to_native(path);
        if (db_get_hash_value(current_database, path, PATH_SEP, &value) != 0 || value == 1) tryOpen = true;
        if (tryOpen) stream = compat_fopen(path, "rb");
        if (stream != NULL) {
            long size = getFileSize(stream);
            fclose(stream);
            if (size < 0 || size > 0x7FFFFFFF) return -1;
            de->flags = 4;
            de->offset = 0;
            de->length = (int)size;
            de->field_C = 0;
            return 0;
        }
    }

    if (current_database->datafile == NULL) return -1;
    if (usePrefix && !db_join_path(path, sizeof(path), current_database->datafile_path, name)) return -1;
    compat_strupr(path);
    if (db_find_dir_entry(path, de) != 0) return -1;
    if (de->flags == 0) de->flags = 16;
    de->flags |= 8;
    return 0;
}


// 0x4AF4F8
// Reads the whole file into [buf], which the caller sized from
// db_dir_entry() (de.length bytes). Every path is bounded by that length
// and short/truncated data is an error, never a partial fill as success.
int db_read_to_buf(const char* filename, unsigned char* buf)
{
    char path[COMPAT_MAX_PATH];
    bool usePrefix;
    FILE* stream;
    int hash_value;
    dir_entry de;

    if (current_database == NULL || filename == NULL || buf == NULL || filename[0] == '\0') return -1;

    usePrefix = true;
    if (filename[0] == '@') {
        if (!db_copy_path(path, sizeof(path), filename + 1)) return -1;
        usePrefix = false;
    } else if (db_path_has_parent_component(filename)) {
        return -1;
    }

    if (current_database->patches_path != NULL) {
        stream = NULL;
        bool tryOpen = false;
        if (usePrefix && !db_join_path(path, sizeof(path), current_database->patches_path, filename)) return -1;
        compat_windows_path_to_native(path);
        if (db_get_hash_value(current_database, path, PATH_SEP, &hash_value) != 0 || hash_value == 1) tryOpen = true;
        if (tryOpen) stream = compat_fopen(path, "rb");
        if (stream != NULL) {
            long size = getFileSize(stream);
            if (size < 0) { fclose(stream); return -1; }
            size_t bytesRead = db_read_with_callback(stream, buf, (size_t)size);
            fclose(stream);
            return bytesRead == (size_t)size ? 0 : -1;
        }
    }

    if (current_database->datafile == NULL || current_database->stream == NULL) return -1;
    if (usePrefix && !db_join_path(path, sizeof(path), current_database->datafile_path, filename)) return -1;
    compat_strupr(path);
    if (db_find_dir_entry(path, &de) == -1) return -1;
    if (!db_validate_dir_entry(&de, db_archive_size(current_database))) return -1;
    if (fseek(current_database->stream, de.offset, SEEK_SET) != 0) return -1;
    if (de.flags == 0) de.flags = 16;

    switch (de.flags & 0xF0) {
    case 16: {
        int produced = lzss_decode_to_buf(current_database->stream, buf, (unsigned int)de.field_C, (size_t)de.length);
        if (produced != de.length) return -1;
        db_note_read((size_t)produced);
        return 0;
    }
    case 32: {
        size_t bytesRead = db_read_with_callback(current_database->stream, buf, (size_t)de.length);
        return bytesRead == (size_t)de.length ? 0 : -1;
    }
    case 64: {
        int remaining = de.length;
        int compressedLeft = de.field_C > 0 ? de.field_C : -1;
        unsigned char* out = buf;
        while (remaining > 0) {
            unsigned short chunkHeader;
            if (fread_short(current_database->stream, &chunkHeader) != 0) return -1;
            if (compressedLeft >= 0) {
                if (compressedLeft < 2) return -1;
                compressedLeft -= 2;
            }
            int chunkLength = chunkHeader & 0x7FFF;
            if (chunkLength == 0) return -1;
            if ((chunkHeader & 0x8000) != 0) {
                if (chunkLength > remaining) return -1;
                if (compressedLeft >= 0 && chunkLength > compressedLeft) return -1;
                size_t bytesRead = db_read_with_callback(current_database->stream, out, (size_t)chunkLength);
                if (bytesRead != (size_t)chunkLength) return -1;
                if (compressedLeft >= 0) compressedLeft -= chunkLength;
                out += chunkLength;
                remaining -= chunkLength;
            } else {
                if (compressedLeft >= 0 && chunkLength > compressedLeft) return -1;
                int produced = lzss_decode_to_buf(current_database->stream, out, (unsigned int)chunkLength, (size_t)remaining);
                if (produced <= 0) return -1;
                if (compressedLeft >= 0) compressedLeft -= chunkLength;
                db_note_read((size_t)produced);
                out += produced;
                remaining -= produced;
            }
        }
        return 0;
    }
    default:
        return -1;
    }
}


// 0x4AF9C4
DB_FILE* db_fopen(const char* filename, const char* mode)
{
    bool usePrefix;
    char path[COMPAT_MAX_PATH];
    FILE* stream;
    bool tryOpen;
    int hash_value;
    int mode_value;
    bool mode_is_text;
    int flags;
    dir_entry de;
    unsigned char* buf;

    if (current_database == NULL || filename == NULL || mode == NULL || filename[0] == '\0') return NULL;
    if (current_database->files_length >= DB_DATABASE_FILE_LIST_CAPACITY) return NULL;

    mode_value = -1;
    mode_is_text = true;
    for (int k = 0; mode[k] != '\0'; k++) {
        switch (mode[k]) {
        case 'b': mode_is_text = false; break;
        case 't': mode_is_text = true; break;
        case '+': case 'a': case 'w': mode_value = 0; break;
        case 'r': mode_value = 1; break;
        default: return NULL;
        }
    }
    if (mode_value == -1) return NULL;

    stream = NULL;
    flags = mode_is_text ? 2 : 1;
    usePrefix = true;
    if (filename[0] == '@') {
        if (!db_copy_path(path, sizeof(path), filename + 1)) return NULL;
        usePrefix = false;
    } else if (db_path_has_parent_component(filename)) {
        return NULL;
    }

    if (current_database->patches_path != NULL) {
        tryOpen = false;
        if (usePrefix && !db_join_path(path, sizeof(path), current_database->patches_path, filename)) return NULL;
        compat_windows_path_to_native(path);
        if (mode_value == 0) {
            db_add_hash_entry_to_database(current_database, path, PATH_SEP);
            tryOpen = true;
        } else if (db_get_hash_value(current_database, path, PATH_SEP, &hash_value) != 0 || hash_value == 1) {
            tryOpen = true;
        }
        if (tryOpen) stream = compat_fopen(path, mode);
        if (stream != NULL) return db_add_fp_rec(stream, NULL, 0, flags | 0x4, 0);
    }

    if (mode_value == 0) return NULL;
    if (current_database->datafile == NULL || current_database->stream == NULL) return NULL;
    if (usePrefix && !db_join_path(path, sizeof(path), current_database->datafile_path, filename)) return NULL;
    compat_strupr(path);
    if (db_find_dir_entry(path, &de) == -1) return NULL;
    if (!db_validate_dir_entry(&de, db_archive_size(current_database))) return NULL;
    if (fseek(current_database->stream, de.offset, SEEK_SET) != 0) return NULL;
    if (de.flags == 0) de.flags = 16;

    switch (de.flags & 0xF0) {
    case 16: {
        buf = (unsigned char*)internal_malloc(de.length > 0 ? (size_t)de.length : 1);
        if (buf == NULL) return NULL;
        int produced = lzss_decode_to_buf(current_database->stream, buf, (unsigned int)de.field_C, (size_t)de.length);
        if (produced != de.length) { internal_free(buf); return NULL; }
        return db_add_fp_rec(NULL, buf, de.length, flags | 0x10 | 0x8, de.field_C);
    }
    case 32:
        return db_add_fp_rec(current_database->stream, NULL, de.length, flags | 0x20 | 0x8, de.field_C);
    case 64:
        buf = (unsigned char*)internal_malloc(0x4000);
        if (buf == NULL) return NULL;
        return db_add_fp_rec(current_database->stream, buf, de.length, flags | 0x40 | 0x8, de.field_C);
    default:
        return NULL;
    }
}

int db_fclose(DB_FILE* stream)
{
    return db_delete_fp_rec(stream);
}


// 0x4AFD50
size_t db_fread(void* ptr, size_t size, size_t count, DB_FILE* stream)
{
    if (!db_stream_is_open(stream) || ptr == NULL || size == 0 || count == 0) return 0;
    if (count > (size_t)-1 / size) return 0;
    size_t total = size * count;
    unsigned char* buf = (unsigned char*)ptr;

    if ((stream->flags & 0x4) != 0) {
        if (stream->uncompressed_file_stream == NULL) return 0;
        return db_read_with_callback(stream->uncompressed_file_stream, buf, total) / size;
    }
    if (stream->field_10 <= 0) return 0;
    size_t elements = (size_t)stream->field_10 / size;
    if (elements > count) elements = count;
    size_t bytesWanted = elements * size;
    if (bytesWanted == 0) return 0;

    switch (stream->flags & 0xF0) {
    case 16: {
        if (stream->field_1C == NULL || stream->field_20 == NULL) return 0;
        long available = (long)stream->buffer_length - (long)(stream->field_20 - stream->field_1C);
        if (available <= 0) return 0;
        if (bytesWanted > (size_t)available) {
            bytesWanted = (size_t)available - ((size_t)available % size);
            if (bytesWanted == 0) return 0;
        }
        memcpy(buf, stream->field_20, bytesWanted);
        stream->field_20 += bytesWanted;
        stream->field_10 -= (int)bytesWanted;
        db_note_read(bytesWanted);
        return bytesWanted / size;
    }
    case 32: {
        if (stream->database->stream == NULL) return 0;
        if (fseek(stream->database->stream, stream->field_18, SEEK_SET) != 0) return 0;
        size_t bytesRead = db_read_with_callback(stream->database->stream, buf, bytesWanted);
        long pos = ftell(stream->database->stream);
        stream->field_18 = pos >= 0 ? (int)pos : stream->field_18 + (int)bytesRead;
        stream->field_10 -= (int)bytesRead;
        if (stream->field_10 < 0) stream->field_10 = 0;
        return bytesRead / size;
    }
    case 64: {
        if (stream->field_1C == NULL || stream->field_20 == NULL) return 0;
        size_t done = 0;
        while (done < bytesWanted) {
            long available = (long)stream->buffer_length - (long)(stream->field_20 - stream->field_1C);
            if (available <= 0) {
                if (!db_preload_buffer(stream)) break;
                available = (long)stream->buffer_length - (long)(stream->field_20 - stream->field_1C);
                if (available <= 0) break;
            }
            size_t chunk = bytesWanted - done;
            if (chunk > (size_t)available) chunk = (size_t)available;
            memcpy(buf + done, stream->field_20, chunk);
            stream->field_20 += chunk;
            stream->field_10 -= (int)chunk;
            done += chunk;
            db_note_read(chunk);
        }
        if (stream->field_10 < 0) stream->field_10 = 0;
        return done / size;
    }
    default:
        return 0;
    }
}


// 0x4B02A0
int db_fgetc(DB_FILE* stream)
{
    int ch = -1;
    if (!db_stream_is_open(stream)) return -1;

    if ((stream->flags & 0x4) != 0) {
        if (stream->uncompressed_file_stream == NULL) return -1;
        ch = fgetc(stream->uncompressed_file_stream);
    } else {
        switch (stream->flags & 0xF0) {
        case 16: {
            if (stream->field_10 <= 0 || stream->field_20 == NULL) break;
            long available = (long)stream->buffer_length - (long)(stream->field_20 - stream->field_1C);
            if (available <= 0) break;
            ch = *stream->field_20++;
            stream->field_10--;
            if (stream->field_10 > 0 && available > 1 && (stream->flags & 0x2) != 0 && ch == '\r'
                && *stream->field_20 == '\n') {
                stream->field_20++;
                stream->field_10--;
                ch = '\n';
            }
            break;
        }
        case 32: {
            if (stream->field_10 <= 0 || stream->database->stream == NULL) break;
            if (fseek(stream->database->stream, stream->field_18, SEEK_SET) != 0) break;
            ch = fgetc(stream->database->stream);
            if (ch == EOF) { ch = -1; break; }
            stream->field_10--;
            if (stream->field_10 > 0 && (stream->flags & 0x2) != 0 && ch == '\r') {
                int next_ch = fgetc(stream->database->stream);
                if (next_ch == '\n') { stream->field_10--; ch = '\n'; }
                else if (next_ch != EOF) ungetc(next_ch, stream->database->stream);
            }
            long pos = ftell(stream->database->stream);
            if (pos >= 0) stream->field_18 = (int)pos;
            break;
        }
        case 64: {
            if (stream->field_10 <= 0 || stream->field_1C == NULL) break;
            long available = (long)stream->buffer_length - (long)(stream->field_20 - stream->field_1C);
            if (available <= 0) {
                if (!db_preload_buffer(stream)) break;
                available = (long)stream->buffer_length - (long)(stream->field_20 - stream->field_1C);
                if (available <= 0) break;
            }
            ch = *stream->field_20++;
            stream->field_10--;
            available--;
            if (stream->field_10 > 0 && (stream->flags & 0x2) != 0 && ch == '\r') {
                if (available <= 0 && db_preload_buffer(stream)) {
                    available = (long)stream->buffer_length - (long)(stream->field_20 - stream->field_1C);
                }
                if (available > 0 && *stream->field_20 == '\n') {
                    stream->field_20++;
                    stream->field_10--;
                    ch = '\n';
                }
            }
            break;
        }
        default: break;
        }
    }
    if (ch != -1) db_note_read(1);
    return ch;
}


// 0x4B03F0
int db_ungetc(int ch, DB_FILE* stream)
{
    if (!db_stream_is_open(stream) || ch == EOF) return EOF;
    if ((stream->flags & 0x4) != 0) {
        if (stream->uncompressed_file_stream == NULL) return EOF;
        return ungetc(ch, stream->uncompressed_file_stream);
    }
    // NOTE: Original does not push `ch` back; it steps back in the stream.
    switch (stream->flags & 0xF0) {
    case 16:
    case 64:
        if (stream->field_1C != NULL && stream->field_20 > stream->field_1C
            && stream->field_10 < stream->field_C) {
            stream->field_20--;
            stream->field_10++;
            return ch;
        }
        return EOF;
    case 32:
        if (stream->database->stream != NULL && stream->field_18 > stream->field_14
            && stream->field_10 < stream->field_C) {
            stream->field_18--;
            stream->field_10++;
            return ch;
        }
        return EOF;
    default:
        return EOF;
    }
}


// 0x4B04A4
char* db_fgets(char* string, size_t size, DB_FILE* stream)
{
    if (!db_stream_is_open(stream) || string == NULL || size == 0) return NULL;
    if ((stream->flags & 0x4) != 0) {
        if (stream->uncompressed_file_stream == NULL) return NULL;
        return fgets(string, size, stream->uncompressed_file_stream);
    }
    size_t index = 0;
    while (index + 1 < size) {
        int ch = db_fgetc(stream);
        if (ch == -1) break;
        string[index++] = (char)ch;
        if (ch == '\n') break;
    }
    string[index] = '\0';
    return index != 0 ? string : NULL;
}


// 0x4B051C
int db_fseek(DB_FILE* stream, long offset, int origin)
{
    if (!db_stream_is_open(stream)) return -1;
    if ((stream->flags & 0x4) != 0) {
        if (stream->uncompressed_file_stream == NULL) return -1;
        return fseek(stream->uncompressed_file_stream, offset, origin);
    }
    long current_offset = db_ftell(stream);
    long long target;
    switch (origin) {
    case SEEK_SET: target = offset; break;
    case SEEK_CUR: target = (long long)current_offset + offset; break;
    case SEEK_END: target = (long long)stream->field_C + offset; break;
    default: return -1;
    }
    if (target < 0 || target > stream->field_C) return -1;
    long targetOffset = (long)target;

    switch (stream->flags & 0xF0) {
    case 16:
        if (stream->field_1C == NULL) return -1;
        stream->field_20 = stream->field_1C + targetOffset;
        stream->field_10 = stream->field_C - (int)targetOffset;
        return 0;
    case 32:
        if (stream->database->stream == NULL) return -1;
        if (fseek(stream->database->stream, (long)stream->field_14 + targetOffset, SEEK_SET) != 0) return -1;
        stream->field_18 = stream->field_14 + (int)targetOffset;
        stream->field_10 = stream->field_C - (int)targetOffset;
        return 0;
    case 64: {
        if (stream->field_1C == NULL || stream->field_20 == NULL) return -1;
        long cursorOffset = (long)stream->field_C - stream->field_10;
        long bufferStart = cursorOffset - (long)(stream->field_20 - stream->field_1C);
        if (targetOffset >= bufferStart && targetOffset < bufferStart + stream->buffer_length) {
            stream->field_20 = stream->field_1C + (targetOffset - bufferStart);
            stream->field_10 = stream->field_C - (int)targetOffset;
            return 0;
        }
        if (targetOffset == stream->field_C && targetOffset == bufferStart + stream->buffer_length) {
            stream->field_20 = stream->field_1C + stream->buffer_length;
            stream->field_10 = 0;
            return 0;
        }
        stream->field_10 = stream->field_C;
        stream->field_18 = stream->field_14;
        stream->compressed_remaining = stream->compressed_length > 0 ? stream->compressed_length : -1;
        stream->buffer_length = 0;
        stream->field_20 = stream->field_1C + 0x4000;
        long toSkip = targetOffset;
        while (toSkip > 0) {
            long available = (long)stream->buffer_length - (long)(stream->field_20 - stream->field_1C);
            if (available <= 0) {
                if (!db_preload_buffer(stream)) {
                    stream->field_10 = stream->field_C - (int)(targetOffset - toSkip);
                    return -1;
                }
                available = (long)stream->buffer_length - (long)(stream->field_20 - stream->field_1C);
                if (available <= 0) {
                    stream->field_10 = stream->field_C - (int)(targetOffset - toSkip);
                    return -1;
                }
            }
            long chunk = toSkip < available ? toSkip : available;
            stream->field_20 += chunk;
            stream->field_10 -= (int)chunk;
            toSkip -= chunk;
        }
        stream->field_10 = stream->field_C - (int)targetOffset;
        return 0;
    }
    default:
        return -1;
    }
}


// 0x4B06A8
long db_ftell(DB_FILE* stream)
{
    if (!db_stream_is_open(stream)) return -1;
    if ((stream->flags & 0x4) != 0) {
        if (stream->uncompressed_file_stream == NULL) return -1;
        return ftell(stream->uncompressed_file_stream);
    }
    switch (stream->flags & 0xF0) {
    case 16: case 32: case 64:
        return (long)stream->field_C - stream->field_10;
    default:
        return -1;
    }
}


// 0x4B06F4
void db_rewind(DB_FILE* stream)
{
    if (!db_stream_is_open(stream)) return;
    if ((stream->flags & 0x4) != 0) {
        if (stream->uncompressed_file_stream != NULL) rewind(stream->uncompressed_file_stream);
        return;
    }
    switch (stream->flags & 0xF0) {
    case 16:
        stream->field_10 = stream->field_C;
        stream->field_20 = stream->field_1C;
        break;
    case 32:
        stream->field_18 = stream->field_14;
        stream->field_10 = stream->field_C;
        break;
    case 64:
        stream->field_10 = stream->field_C;
        stream->buffer_length = 0;
        stream->field_20 = stream->field_1C != NULL ? stream->field_1C + 0x4000 : NULL;
        stream->field_18 = stream->field_14;
        stream->compressed_remaining = stream->compressed_length > 0 ? stream->compressed_length : -1;
        db_preload_buffer(stream);
        break;
    default: break;
    }
}

size_t db_fwrite(const void* buf, size_t size, size_t count, DB_FILE* stream)
{
    if (db_stream_is_open(stream) && buf != NULL && size != 0 && count != 0
        && (stream->flags & 0x4) != 0 && stream->uncompressed_file_stream != NULL) {
        return fwrite(buf, size, count, stream->uncompressed_file_stream);
    }
    return 0;
}

// 0x4B077C
int db_fputc(int ch, DB_FILE* stream)
{
    if (db_stream_is_open(stream) && (stream->flags & 0x4) != 0 && stream->uncompressed_file_stream != NULL) {
        return fputc(ch, stream->uncompressed_file_stream);
    }

    return -1;
}

// 0x4B0794
int db_fputs(const char* string, DB_FILE* stream)
{
    if (db_stream_is_open(stream) && string != NULL && (stream->flags & 0x4) != 0 && stream->uncompressed_file_stream != NULL) {
        return fputs(string, stream->uncompressed_file_stream);
    }

    return -1;
}

// 0x4B07AC
int db_freadByte(DB_FILE* stream, unsigned char* c)
{
    if (c == NULL) return -1;
    int value = db_fgetc(stream);
    if (value == -1) {
        return -1;
    }

    *c = value & 0xFF;

    return 0;
}

// 0x4B07C0
int db_freadShort(DB_FILE* stream, unsigned short* s)
{
    if (s == NULL) return -1;
    unsigned char high;
    unsigned char low;

    // NOTE: Uninline.
    if (db_freadByte(stream, &high) == -1) {
        return -1;
    }

    // NOTE: Uninline.
    if (db_freadByte(stream, &low) == -1) {
        return -1;
    }

    *s = (high << 8) | low;

    return 0;
}

// 0x4B0820
int db_freadInt(DB_FILE* stream, int* i)
{
    if (i == NULL) return -1;
    unsigned short high;
    unsigned short low;

    if (db_freadShort(stream, &high) == -1) {
        return -1;
    }

    if (db_freadShort(stream, &low) == -1) {
        return -1;
    }

    *i = (high << 16) | low;

    return 0;
}

// 0x4B0820
int db_freadLong(DB_FILE* stream, unsigned long* l)
{
    if (l == NULL) return -1;
    int i;

    if (db_freadInt(stream, &i) == -1) {
        return -1;
    }

    *l = (unsigned long)i;

    return 0;
}

// 0x4B0820
int db_freadFloat(DB_FILE* stream, float* q)
{
    if (q == NULL) return -1;
    unsigned long l;

    if (db_freadLong(stream, &l) == -1) {
        return -1;
    }

    unsigned int bits = (unsigned int)l;
    memcpy(q, &bits, sizeof(*q));

    return 0;
}

// 0x4B0870
int db_fwriteByte(DB_FILE* stream, unsigned char c)
{
    // NOTE: Uninline.
    if (db_fputc(c, stream) == -1) {
        return -1;
    }

    return 0;
};

// 0x4B08A0
int db_fwriteShort(DB_FILE* stream, unsigned short s)
{
    // NOTE: Uninline.
    if (db_fwriteByte(stream, s >> 8) == -1) {
        return -1;
    }

    // NOTE: Uninline.
    if (db_fwriteByte(stream, s & 0xFF) == -1) {
        return -1;
    }

    return 0;
}

// 0x4B08EC
int db_fwriteInt(DB_FILE* stream, int i)
{
    if (db_fwriteShort(stream, i >> 16) == -1) {
        return -1;
    }

    if (db_fwriteShort(stream, i & 0xFFFF) == -1) {
        return -1;
    }

    return 0;
}

// 0x4C6244
int db_fwriteLong(DB_FILE* stream, unsigned long l)
{
    // NOTE: Uninline.
    return db_fwriteInt(stream, l);
}

// 0x4B099C
int db_fwriteFloat(DB_FILE* stream, float q)
{
    unsigned int bits;
    memcpy(&bits, &q, sizeof(bits));
    return db_fwriteLong(stream, bits);
}

// 0x4B09D4
int db_freadByteCount(DB_FILE* stream, unsigned char* c, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    int index;
    unsigned char value;

    for (index = 0; index < count; index++) {
        // NOTE: Uninline.
        if (db_freadByte(stream, &value) == -1) {
            return -1;
        }

        c[index] = value;
    }

    return 0;
}

// 0x4B0A14
int db_freadShortCount(DB_FILE* stream, unsigned short* s, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    int index;
    unsigned short value;

    for (index = 0; index < count; index++) {
        // NOTE: Uninline.
        if (db_freadShort(stream, &value) == -1) {
            return -1;
        }

        s[index] = value;
    }

    return 0;
}

// 0x4B0AB0
int db_freadIntCount(DB_FILE* stream, int* i, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    int index;
    int value;

    for (index = 0; index < count; index++) {
        // NOTE: Uninline.
        if (db_freadInt(stream, &value) == -1) {
            return -1;
        }

        i[index] = value;
    }

    return 0;
}

// 0x4B0AB0
int db_freadLongCount(DB_FILE* stream, unsigned long* l, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    int index;
    unsigned long value;

    for (index = 0; index < count; index++) {
        // NOTE: Uninline.
        if (db_freadLong(stream, &value) == -1) {
            return -1;
        }

        l[index] = value;
    }

    return 0;
}

// 0x4B0AB0
int db_freadFloatCount(DB_FILE* stream, float* q, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    int index;
    float value;

    for (index = 0; index < count; index++) {
        // NOTE: Uninline.
        if (db_freadFloat(stream, &value) == -1) {
            return -1;
        }

        q[index] = value;
    }

    return 0;
}

// 0x4B0B80
int db_fwriteByteCount(DB_FILE* stream, unsigned char* c, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    int index;

    for (index = 0; index < count; index++) {
        // NOTE: Uninline.
        if (db_fwriteByte(stream, c[index]) == -1) {
            return -1;
        }
    }

    return 0;
}

// 0x4B0BC8
int db_fwriteShortCount(DB_FILE* stream, unsigned short* s, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    int index;

    for (index = 0; index < count; index++) {
        // NOTE: Uninline.
        if (db_fwriteShort(stream, s[index]) == -1) {
            return -1;
        }
    }

    return 0;
}

// 0x4B0C3C
int db_fwriteIntCount(DB_FILE* stream, int* i, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    int index;

    for (index = 0; index < count; index++) {
        // NOTE: Uninline.
        if (db_fwriteInt(stream, i[index]) == -1) {
            return -1;
        }
    }

    return 0;
}

// 0x4B0C9C
int db_fwriteLongCount(DB_FILE* stream, unsigned long* l, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    int index;

    for (index = 0; index < count; index++) {
        // NOTE: Uninline.
        if (db_fwriteLong(stream, l[index]) == -1) {
            return -1;
        }
    }

    return 0;
}

// 0x4B0D54
int db_fwriteFloatCount(DB_FILE* stream, float* q, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    int index;

    for (index = 0; index < count; index++) {
        // NOTE: Uninline.
        if (db_fwriteFloat(stream, q[index]) == -1) {
            return -1;
        }
    }

    return 0;
}

// 0x4B0D94
static int db_read_long(FILE* stream, int* value_ptr)
{
    if (stream == NULL || value_ptr == NULL) return -1;
    int c;
    unsigned int value;

    c = fgetc(stream);
    if (c == -1) return -1;
    value = c;

    c = fgetc(stream);
    if (c == -1) return -1;
    value <<= 8;
    value |= c;

    c = fgetc(stream);
    if (c == -1) return -1;
    value <<= 8;
    value |= c;

    c = fgetc(stream);
    if (c == -1) return -1;
    value <<= 8;
    value |= c;

    *value_ptr = (int)value;

    return 0;
}

// 0x4B0DF0
static int db_write_long(FILE* stream, int value)
{
    if (stream == NULL) return -1;
    if (fputc((value >> 24) & 0xFF, stream) == -1) return -1;
    if (fputc((value >> 16) & 0xFF, stream) == -1) return -1;
    if (fputc((value >> 8) & 0xFF, stream) == -1) return -1;
    if (fputc(value & 0xFF, stream) == -1) return -1;
    return 0;
}

// 0x4C5ED0
int db_fprintf(DB_FILE* stream, const char* format, ...)
{
    int rc;
    va_list args;

    va_start(args, format);
    if (format != NULL && db_stream_is_open(stream) && (stream->flags & 0x4) != 0 && stream->uncompressed_file_stream != NULL) {
        rc = vfprintf(stream->uncompressed_file_stream, format, args);
    } else {
        rc = -1;
    }
    va_end(args);

    return rc;
}


// 0x4B0E98
int db_feof(DB_FILE* stream)
{
    if (!db_stream_is_open(stream)) return -1;
    if ((stream->flags & 0x4) != 0) {
        if (stream->uncompressed_file_stream == NULL) return -1;
        return feof(stream->uncompressed_file_stream);
    }
    switch (stream->flags & 0xF0) {
    case 16: case 32: case 64:
        return stream->field_10 <= 0;
    default:
        return -1;
    }
}


// 0x4B0EF0
int db_get_file_list(const char* filespec, char*** filelist, char*** desclist, int desclen)
{
    char path[COMPAT_MAX_PATH];
    char* sep;
    char* filename;
    char* temp = NULL;
    assoc_array ary;
    int count = 0;

    if (current_database == NULL || filespec == NULL || filelist == NULL) return 0;
    if (desclist != NULL && desclen <= 1) return 0;

    char filespec_copy_buffer[COMPAT_MAX_PATH];
    if (!db_copy_path(filespec_copy_buffer, sizeof(filespec_copy_buffer), filespec)) return 0;
    char* filespec_copy = filespec_copy_buffer;
    *filelist = NULL;
    if (desclist != NULL) *desclist = NULL;

    bool usePrefix = true;
    if (filespec_copy[0] == '@') {
        filespec_copy++;
        usePrefix = false;
    } else if (db_path_has_parent_component(filespec_copy)) {
        return 0;
    }

    sep = strrchr(filespec_copy, '\\');
    filename = sep != NULL ? sep + 1 : filespec_copy;
    if (strlen(filename) != 5 || filename[0] != '*' || filename[1] != '.') return 0;

    if (desclist != NULL) {
        temp = (char*)internal_malloc((size_t)desclen);
        if (temp == NULL) return 0;
        temp[0] = '\0';
    }
    if (assoc_init(&ary, 10, desclist != NULL ? (size_t)desclen : 0, NULL) == -1) {
        if (temp != NULL) internal_free(temp);
        return 0;
    }
    if (!usePrefix && !db_copy_path(path, sizeof(path), filespec_copy)) {
        assoc_free(&ary);
        if (temp != NULL) internal_free(temp);
        return 0;
    }

    if (current_database->datafile != NULL && current_database->entries != NULL
        && current_database->root.size > 0) {
        int pos = 0;
        bool havePath = !usePrefix
            || db_join_path(path, sizeof(path), current_database->datafile_path, filespec_copy);
        if (havePath) {
            compat_strupr(path);
            sep = strrchr(path, '\\');
            if (sep != NULL) {
                *sep = '\0';
                char* v3 = path;
                if (path[0] == '.') {
                    v3 = path + 1;
                    if (path[1] == '\\') v3 = path + 2;
                }
                pos = strlen(v3) != 0 ? assoc_search(&(current_database->root), v3) : 0;
                *sep = '\\';
                filename = sep + 1;
            } else {
                filename = path;
                pos = 0;
            }
            if (pos >= 0 && pos < current_database->root.size) {
                for (int index = 0; index < current_database->entries[pos].size; index++) {
                    char* name = current_database->entries[pos].list[index].name;
                    if (name == NULL) continue;
                    size_t name_len = strlen(name);
                    if (name_len > 4
                        && name[name_len - 3] == filename[2]
                        && name[name_len - 2] == filename[3]
                        && name[name_len - 1] == filename[4]) {
                        if (temp != NULL) {
                            temp[0] = '\0';
                            DB_FILE* stream = db_fopen(name, "rb");
                            if (stream != NULL) {
                                if (db_fgets(temp, (size_t)desclen, stream) != NULL) {
                                    size_t len = strlen(temp);
                                    while (len > 0 && (temp[len - 1] == '\n' || temp[len - 1] == '\r')) temp[--len] = '\0';
                                }
                                db_fclose(stream);
                            }
                        }
                        assoc_insert(&ary, name, temp);
                    }
                }
            }
        }
    }

    if (current_database->patches_path != NULL) {
        DB_FIND_DATA find_data;
        bool havePath = !usePrefix
            || db_join_path(path, sizeof(path), current_database->patches_path, filespec_copy);
        if (havePath) {
            compat_windows_path_to_native(path);
            if (db_findfirst(path, &find_data) == 0) {
                do {
                    char* foundName = fileFindGetName(&find_data);
                    if (foundName == NULL || foundName[0] == '\0') continue;
                    if (temp != NULL) {
                        temp[0] = '\0';
                        FILE* stream = compat_fopen(foundName, "rb");
                        if (stream != NULL) {
                            if (fgets(temp, desclen, stream) != NULL) {
                                size_t len = strlen(temp);
                                while (len > 0 && (temp[len - 1] == '\n' || temp[len - 1] == '\r')) temp[--len] = '\0';
                            }
                            fclose(stream);
                        }
                    }
                    assoc_insert(&ary, foundName, temp);
                } while (db_findnext(&find_data) != -1);
                db_findclose(&find_data);
            }
        }
    }

    count = ary.size;
    if (ary.size > 0) {
        // Pointer array + string storage in one chunk; slot size from the
        // longest actual name (at least the historical 13).
        size_t slotSize = 13;
        for (int index = 0; index < ary.size; index++) {
            size_t len = strlen(ary.list[index].name) + 1;
            if (len > slotSize) slotSize = len;
        }
        if ((size_t)ary.size <= (size_t)-1 / (sizeof(char*) + slotSize)) {
            *filelist = (char**)internal_malloc((sizeof(char*) + slotSize) * (size_t)ary.size);
        }
        if (*filelist != NULL) {
            for (int index = 0; index < ary.size; index++) {
                (*filelist)[index] = (char*)*filelist + sizeof(char*) * (size_t)ary.size + slotSize * (size_t)index;
                strcpy((*filelist)[index], ary.list[index].name);
            }
        } else {
            count = 0;
        }
        if (desclist != NULL && count > 0) {
            if ((size_t)ary.size <= (size_t)-1 / (sizeof(char*) + (size_t)desclen)) {
                *desclist = (char**)internal_malloc((sizeof(char*) + (size_t)desclen) * (size_t)ary.size);
            }
            if (*desclist != NULL) {
                for (int index = 0; index < ary.size; index++) {
                    (*desclist)[index] = (char*)*desclist + sizeof(char*) * (size_t)ary.size + (size_t)desclen * (size_t)index;
                    const char* desc = ary.list[index].data != NULL ? (const char*)ary.list[index].data : "";
                    size_t len = strlen(desc);
                    if (len >= (size_t)desclen) len = (size_t)desclen - 1;
                    memcpy((*desclist)[index], desc, len);
                    (*desclist)[index][len] = '\0';
                }
            }
        }
    }

    assoc_free(&ary);
    if (temp != NULL) internal_free(temp);
    return count;
}

void db_free_file_list(char*** file_list, char*** desclist)
{
    if (file_list != NULL) {
        if (*file_list != NULL) {
            internal_free(*file_list);
            *file_list = NULL;
        }
    }

    if (desclist != NULL) {
        if (*desclist != NULL) {
            internal_free(*desclist);
            *desclist = NULL;
        }
    }
}

// NOTE: Originally not static.
//
// 0x4B1554
static int db_assoc_load_dir_entry(FILE* stream, void* buffer, size_t size, int flags)
{
    dir_entry* de;
    if (size != sizeof(*de)) return -1;

    de = (dir_entry*)buffer;
    if (db_read_long(stream, &(de->flags)) != 0) return -1;
    if (db_read_long(stream, &(de->offset)) != 0) return -1;
    if (db_read_long(stream, &(de->length)) != 0) return -1;
    if (db_read_long(stream, &(de->field_C)) != 0) return -1;

    return 0;
}

// NOTE: Originally not static.
//
// 0x4B159C
static int db_assoc_save_dir_entry(FILE* stream, void* buffer, size_t size, int flags)
{
    dir_entry* de;

    if (size != sizeof(*de)) return -1;

    de = (dir_entry*)buffer;
    if (db_write_long(stream, de->flags) != 0) return -1;
    if (db_write_long(stream, de->offset) != 0) return -1;
    if (db_write_long(stream, de->length) != 0) return -1;
    if (db_write_long(stream, de->field_C) != 0) return -1;

    return 0;
}

// NOTE: Originally not static.
//
// 0x4B15E4
static int db_assoc_load_db_dir_entry(DB_FILE* stream, void* buffer, size_t size, int flags)
{
    dir_entry* de;
    if (size != sizeof(*de)) return -1;

    de = (dir_entry*)buffer;
    if (db_freadInt32(stream, &(de->flags)) != 0) return -1;
    if (db_freadInt32(stream, &(de->offset)) != 0) return -1;
    if (db_freadInt32(stream, &(de->length)) != 0) return -1;
    if (db_freadInt32(stream, &(de->field_C)) != 0) return -1;

    return 0;
}

// NOTE: Originally not static.
//
// 0x4B162C
static int db_assoc_save_db_dir_entry(DB_FILE* stream, void* buffer, size_t size, int flags)
{
    dir_entry* de;

    if (size != sizeof(*de)) return -1;

    de = (dir_entry*)buffer;
    if (db_fwriteInt32(stream, de->flags) != 0) return -1;
    if (db_fwriteInt32(stream, de->offset) != 0) return -1;
    if (db_fwriteInt32(stream, de->length) != 0) return -1;
    if (db_fwriteInt32(stream, de->field_C) != 0) return -1;

    return 0;
}


// 0x4B1A98
long db_filelength(DB_FILE* stream)
{
    if (!db_stream_is_open(stream)) return -1;
    if ((stream->flags & 0x4) != 0) {
        if (stream->uncompressed_file_stream == NULL) return -1;
        return getFileSize(stream->uncompressed_file_stream);
    }
    return stream->field_C;
}

void db_register_mem(db_malloc_func* malloc_func, db_strdup_func* strdup_func, db_free_func* free_func)
{
    if (!db_used_malloc) {
        if (malloc_func != NULL && strdup_func != NULL && free_func != NULL) {
            db_malloc = malloc_func;
            db_strdup = strdup_func;
            db_free = free_func;
        } else {
            db_malloc = db_default_malloc;
            db_strdup = db_default_strdup;
            db_free = db_default_free;
        }
    }
}

// 0x4B1B14
void db_register_callback(db_read_callback* callback, size_t threshold)
{
    if (callback != NULL && threshold != 0) {
        read_callback = callback;
        read_threshold = threshold;
    } else {
        read_callback = NULL;
        read_threshold = 16384;
    }
    read_count = 0;
}

// 0x4B1B2C
static int db_create_database(DB_DATABASE** database_ptr)
{
    int index;

    if (database_ptr == NULL) {
        return -1;
    }
    *database_ptr = NULL;

    for (index = 0; index < DB_DATABASE_LIST_CAPACITY; index++) {
        if (database_list[index] == NULL) {
            database_list[index] = (DB_DATABASE*)internal_malloc(sizeof(DB_DATABASE));
            if (database_list[index] == NULL) {
                return -1;
            }

            memset(database_list[index], 0, sizeof(DB_DATABASE));
            *database_ptr = database_list[index];

            return 0;
        }
    }

    return -1;
}

// 0x4B1B98
static int db_destroy_database(DB_DATABASE** database_ptr)
{
    if (database_ptr == NULL) {
        return -1;
    }

    if (*database_ptr == NULL) {
        return -1;
    }

    db_free(*database_ptr);
    *database_ptr = NULL;

    return 0;
}

static int db_init_database(DB_DATABASE* database, const char* datafile, const char* datafile_path)
{
    assoc_func_list funcs;
    int index;
    const char* v1;
    size_t v2;

    if (database == NULL) {
        return -1;
    }

    if (datafile == NULL) {
        return 0;
    }

    database->datafile = internal_strdup(datafile);
    if (database->datafile == NULL) {
        return -1;
    }

    database->stream = compat_fopen(database->datafile, "rb");
    if (database->stream == NULL) {
        return -1;
    }

    long archiveSize = getFileSize(database->stream);
    if (archiveSize < 0) {
        return -1;
    }

    // Root entries carry no value data the engine reads; datasize 0 tells
    // assoc_load to cap-and-consume whatever the header claims.
    if (assoc_init(&(database->root), 0, 0, NULL) != 0) {
        return -1;
    }

    if (assoc_load(database->stream, &(database->root), 0) != 0) {
        return -1;
    }

    if (database->root.size < 0 || database->root.size > 65536) {
        return -1;
    }

    if (database->root.size > 0) {
        database->entries = (assoc_array*)internal_malloc(sizeof(*database->entries) * (size_t)database->root.size);
        if (database->entries == NULL) {
            return -1;
        }
        memset(database->entries, 0, sizeof(*database->entries) * (size_t)database->root.size);
    }

    funcs.loadFunc = db_assoc_load_dir_entry;
    funcs.saveFunc = db_assoc_save_dir_entry;
    funcs.loadFuncDB = NULL;
    funcs.saveFuncDB = NULL;
    funcs.newLoadFunc = NULL;

    for (index = 0; index < database->root.size; index++) {
        if (assoc_init(&(database->entries[index]), 0, sizeof(dir_entry), &funcs) != 0) {
            return -1;
        }

        if (assoc_load(database->stream, &(database->entries[index]), 0) != 0) {
            return -1;
        }

        // Validate every entry against the archive before anything can
        // seek/read through it.
        for (int entryIndex = 0; entryIndex < database->entries[index].size; entryIndex++) {
            dir_entry* de = (dir_entry*)database->entries[index].list[entryIndex].data;
            if (de == NULL || !db_validate_dir_entry(de, archiveSize)) {
                return -1;
            }
        }
    }

    if (datafile_path != NULL && strlen(datafile_path) != 0) {
        v1 = datafile_path;
        if (datafile_path[0] == PATH_SEP) {
            v1 = datafile_path + 1;
        }
    } else {
        v1 = ".\\";
    }

    v2 = strlen(v1);
    database->datafile_path = (char*)internal_malloc(v2 + 2);
    if (database->datafile_path == NULL) {
        return -1;
    }

    strcpy(database->datafile_path, v1);

    if (v2 == 0 || database->datafile_path[v2 - 1] != '\\') {
        database->datafile_path[v2] = '\\';
        database->datafile_path[v2 + 1] = '\0';
    }

    return 0;
}


// 0x4B1DE0
// Idempotent: every pointer is nulled after close/free.

// 0x4B1DE0
// Idempotent: every pointer is nulled after close/free.
static void db_exit_database(DB_DATABASE* database)
{
    int index;

    if (database == NULL) {
        return;
    }

    if (database->stream != NULL) {
        fclose(database->stream);
        database->stream = NULL;
    }

    if (database->datafile != NULL) {
        internal_free(database->datafile);
        database->datafile = NULL;
    }

    if (database->entries != NULL) {
        for (index = 0; index < database->root.size; index++) {
            assoc_free(&(database->entries[index]));
        }
        internal_free(database->entries);
        database->entries = NULL;
    }

    assoc_free(&(database->root));

    if (database->datafile_path != NULL) {
        internal_free(database->datafile_path);
        database->datafile_path = NULL;
    }
}

static int db_init_patches(DB_DATABASE* database, const char* path)
{
    size_t path_len;

    if (database == NULL) {
        return -1;
    }

    if (path == NULL) {
        database->patches_path = NULL;
        return 0;
    }

    path_len = strlen(path);
    if (path_len == 0) {
        database->patches_path = empty_patches_path;
        return 0;
    }

    database->patches_path = (char*)internal_malloc(path_len + 2);
    if (database->patches_path == NULL) {
        return -1;
    }

    database->should_free_patches_path = true;
    strcpy(database->patches_path, path);

    if (database->patches_path[path_len - 1] != '\\') {
        database->patches_path[path_len] = PATH_SEP;
        database->patches_path[path_len + 1] = '\0';
    }

    return 0;
}

// 0x4B1F10
static void db_exit_patches(DB_DATABASE* database)
{
    if (database == NULL) {
        return;
    }

    if (database->patches_path != NULL) {
        if (database->should_free_patches_path == true) {
            internal_free(database->patches_path);
        }
    }

    database->patches_path = NULL;
    database->should_free_patches_path = false;
}

// 0x4B1F3C
static int db_init_hash_table(DB_DATABASE* database)
{
    if (!hash_is_on || database == NULL) {
        return -1;
    }

    if (database->hash_table == NULL) {
        database->hash_table = (unsigned char*)internal_malloc(DB_HASH_TABLE_SIZE);
        if (database->hash_table == NULL) {
            return -1;
        }
        memset(database->hash_table, 0, DB_HASH_TABLE_SIZE);
    }

    if (db_reset_hash_table(database) != 0) {
        internal_free(database->hash_table);
        database->hash_table = NULL;
        return -1;
    }

    return 0;
}

void db_enable_hash_table()
{
    hash_is_on = true;
}

// 0x4B1F9C
static int db_reset_hash_table(DB_DATABASE* database)
{
    if (!hash_is_on) {
        return -1;
    }

    if (database == NULL) {
        return -1;
    }

    if (database->patches_path == NULL) {
        return -1;
    }

    if (database->hash_table == NULL) {
        database->hash_table = (unsigned char*)internal_malloc(DB_HASH_TABLE_SIZE);
        if (database->hash_table == NULL) {
            return -1;
        }
    }

    memset(database->hash_table, 0, DB_HASH_TABLE_SIZE);

    return db_fill_hash_table(database, database->patches_path);
}

// NOTE: Originally not static, but that would require exposing `DB_DATABASE`
// which is most likely considered implementation detail.
//
static int db_fill_hash_table(DB_DATABASE* database, const char* path)
{
    return db_fill_hash_table_depth(database, path, 0);
}

static int db_fill_hash_table_depth(DB_DATABASE* database, const char* path, int depth)
{
    char pattern[COMPAT_MAX_PATH];
    DB_FIND_DATA find_data;

    if (!hash_is_on || database == NULL || database->hash_table == NULL || path == NULL) {
        return -1;
    }
    if (depth > 32) {
        return -1;
    }

#if defined(_WIN32)
    if (snprintf(pattern, sizeof(pattern), "%s%s", path, "*.*") >= (int)sizeof(pattern)) {
        return -1;
    }
#else
    if (snprintf(pattern, sizeof(pattern), "%s%s", path, "*") >= (int)sizeof(pattern)) {
        return -1;
    }
#endif
    compat_windows_path_to_native(pattern);

    if (db_findfirst(pattern, &find_data) != -1) {
        do {
            bool is_directory = fileFindIsDirectory(&find_data);
            char* filename = fileFindGetName(&find_data);
            if (filename == NULL || filename[0] == '\0') {
                continue;
            }

            if (is_directory) {
                if (strcmp(filename, ".") != 0 && strcmp(filename, "..") != 0) {
                    char subPattern[COMPAT_MAX_PATH];
                    if (snprintf(subPattern, sizeof(subPattern), "%s%s%c", path, filename, PATH_SEP) < (int)sizeof(subPattern)) {
                        db_fill_hash_table_depth(database, subPattern, depth + 1);
                    }
                }
            } else {
                db_add_hash_entry_to_database(database, filename, PATH_SEP);
            }
        } while (db_findnext(&find_data) != -1);

        db_findclose(&find_data);
    }

    return 0;
}

// 0x4B2154

int db_reset_hash_tables()
{
    int index;

    if (!hash_is_on) {
        return -1;
    }

    for (index = 0; index < DB_DATABASE_LIST_CAPACITY; index++) {
        if (database_list[index] != NULL) {
            db_reset_hash_table(database_list[index]);
        }
    }

    return 0;
}

// 0x4B218C
int db_add_hash_entry(const char* path, int sep)
{
    if (!hash_is_on) {
        return -1;
    }

    if (current_database == NULL) {
        return -1;
    }

    if (current_database->hash_table == NULL) {
        return -1;
    }

    if (path == NULL) {
        return -1;
    }

    return db_add_hash_entry_to_database(current_database, path, sep);
}

// 0x4B21E0
static int db_add_hash_entry_to_database(DB_DATABASE* database, const char* path, int sep)
{
    unsigned int key;

    if (!hash_is_on) {
        return -1;
    }

    if (database == NULL) {
        return -1;
    }

    if (database->hash_table == NULL) {
        return -1;
    }

    if (db_hash_string_to_key(path, sep, &key) != 0) {
        return -1;
    }

    return db_set_hash_value(database, key, 1);
}

// 0x4B2258
static int db_set_hash_value(DB_DATABASE* database, unsigned int key, unsigned char enabled)
{
    if (!hash_is_on || database == NULL || database->hash_table == NULL) {
        return -1;
    }

    if (key >= 0x8000) {
        return -1;
    }

    if (enabled) {
        database->hash_table[key / 8] |= (unsigned char)(1 << (key % 8));
    } else {
        database->hash_table[key / 8] &= (unsigned char)~(1 << (key % 8));
    }

    return 0;
}

// 0x4B2304

static int db_get_hash_value(DB_DATABASE* database, const char* path, int sep, int* value_ptr)
{
    unsigned int key;

    if (!hash_is_on) {
        return -1;
    }

    if (database->hash_table == NULL) {
        return -1;
    }

    if (path == NULL) {
        return -1;
    }

    if (db_hash_string_to_key(path, sep, &key) != 0) {
        return -1;
    }

    if (key >= 0x8000 || value_ptr == NULL) {
        return -1;
    }

    *value_ptr = (database->hash_table[key / 8] >> (key % 8)) & 1;

    return 0;
}

// 0x4B2394
static int db_hash_string_to_key(const char* path, int sep, unsigned int* key_ptr)
{
    if (path == NULL || key_ptr == NULL) {
        return -1;
    }

    char* copy = (char*)internal_strdup(path);
    if (copy == NULL) {
        return -1;
    }
    compat_strupr(copy);

    char* pch = strrchr(copy, sep);
    char* filename = pch != NULL ? pch + 1 : copy;

    unsigned int key = 1;
    for (size_t index = 0; filename[index] != '\0'; index++) {
        key *= (unsigned char)filename[index];
        key &= 0x7FFFFFFF;
    }

    *key_ptr = key & 0x7FFF;

    internal_free(copy);

    return 0;
}

static void db_exit_hash_table(DB_DATABASE* database)
{
    if (database == NULL) {
        return;
    }
    if (database->hash_table != NULL) {
        internal_free(database->hash_table);
    }
    database->hash_table = NULL;
}


// 0x4B2444
// Takes ownership of [stream] (patch files) / [a2] (decoded/chunk buffer);
// on failure both are released here. For type 32/64 [stream] is the shared
// database stream and is never closed here.
static DB_FILE* db_add_fp_rec(FILE* stream, unsigned char* a2, int a3, int flags, int compressed_length)
{
    int pos;
    int type = flags & 0xF0;
    bool valid = current_database != NULL && a3 >= 0 && compressed_length >= 0
        && (((flags & 0x4) != 0 && stream != NULL)
            || (type == 16 && a2 != NULL)
            || (type == 32 && stream != NULL)
            || (type == 64 && stream != NULL && a2 != NULL));
    if (!valid || current_database->files_length >= DB_DATABASE_FILE_LIST_CAPACITY
        || db_find_empty_position(&pos) != 0) {
        if ((flags & 0x4) != 0 && stream != NULL) fclose(stream);
        if (a2 != NULL) internal_free(a2);
        return NULL;
    }
    DB_FILE* file = &(current_database->files[pos]);
    memset(file, 0, sizeof(*file));
    file->database = current_database;
    file->flags = flags;
    file->field_8 = 1;
    if ((flags & 0x4) != 0) {
        file->uncompressed_file_stream = stream;
    } else {
        file->field_C = a3;
        file->field_10 = a3;
        file->compressed_length = compressed_length;
        file->compressed_remaining = compressed_length > 0 ? compressed_length : -1;
        switch (type) {
        case 16:
            file->field_1C = a2;
            file->field_20 = a2;
            file->buffer_length = a3;
            break;
        case 32:
        case 64: {
            long posInArchive = ftell(stream);
            if (posInArchive < 0) {
                memset(file, 0, sizeof(*file));
                if (a2 != NULL) internal_free(a2);
                return NULL;
            }
            file->field_14 = (int)posInArchive;
            file->field_18 = (int)posInArchive;
            if (type == 64) {
                file->field_1C = a2;
                file->field_20 = a2 + 0x4000;
                file->buffer_length = 0;
            }
            break;
        }
        }
    }
    current_database->files_length++;
    return file;
}


// 0x4B2664
static int db_delete_fp_rec(DB_FILE* stream)
{
    // Immediate double-close is rejected (record is zeroed on first close).
    // A stale pointer whose slot was reused is indistinguishable via this API.
    if (!db_stream_is_open(stream)) return -1;
    DB_DATABASE* database = stream->database;
    if ((stream->flags & 0x4) != 0) {
        if (stream->uncompressed_file_stream != NULL) fclose(stream->uncompressed_file_stream);
    } else if ((stream->flags & 0xF0) == 16 || (stream->flags & 0xF0) == 64) {
        if (stream->field_1C != NULL) internal_free(stream->field_1C);
    }
    if (database->files_length > 0) database->files_length -= 1;
    memset(stream, 0, sizeof(*stream));
    return 0;
}

static int db_find_empty_position(int* position_ptr)
{
    int index;

    if (position_ptr == NULL || current_database == NULL) {
        return -1;
    }

    if (current_database->files_length >= DB_DATABASE_FILE_LIST_CAPACITY) {
        return -1;
    }

    for (index = 0; index < DB_DATABASE_FILE_LIST_CAPACITY; index++) {
        if (current_database->files[index].field_8 == 0) {
            *position_ptr = index;
            return 0;
        }
    }

    return -1;
}


// 0x4B2714
static int db_find_dir_entry(char* path, dir_entry* de)
{
    if (current_database == NULL || current_database->datafile == NULL
        || path == NULL || de == NULL || current_database->entries == NULL
        || current_database->root.size <= 0) {
        return -1;
    }
    char* normalized_path = path;
    if (path[0] == '.') {
        normalized_path = path + 1;
        if (path[1] == '\\') normalized_path = path + 2;
    }
    if (normalized_path[0] == '\0') return -1;
    int pos = (int)strlen(normalized_path) - 1;
    while (pos >= 0 && normalized_path[pos] != '\\') pos--;
    int dir_index;
    if (pos >= 0) {
        normalized_path[pos] = '\0';
        dir_index = assoc_search(&(current_database->root), normalized_path);
        normalized_path[pos] = '\\';
    } else {
        dir_index = 0;
    }
    if (dir_index < 0 || dir_index >= current_database->root.size) return -1;
    int entry_index = assoc_search(&(current_database->entries[dir_index]), normalized_path + pos + 1);
    if (entry_index < 0 || entry_index >= current_database->entries[dir_index].size) return -1;
    void* data = current_database->entries[dir_index].list[entry_index].data;
    if (data == NULL) return -1;
    *de = *((dir_entry*)data);
    if (!db_validate_dir_entry(de, db_archive_size(current_database))) return -1;
    return 0;
}

static int db_findfirst(const char* path, DB_FIND_DATA* findData)
{
    if (path == NULL || findData == NULL) return -1;
#if defined(_WIN32)
    findData->hFind = FindFirstFileA(path, &(findData->ffd));
    if (findData->hFind == INVALID_HANDLE_VALUE) {
        return -1;
    }
#else
    if (!db_copy_path(findData->path, sizeof(findData->path), path)) return -1;
    findData->dir = NULL;
    findData->entry = NULL;

    char drive[COMPAT_MAX_DRIVE];
    char dir[COMPAT_MAX_DIR];
    if (!compat_splitpath_s(path, drive, sizeof(drive), dir, sizeof(dir), NULL, 0, NULL, 0)) {
        return -1;
    }

    char basePath[COMPAT_MAX_PATH];
    if (!compat_makepath_s(basePath, sizeof(basePath), drive, dir, NULL, NULL)) {
        return -1;
    }

    compat_resolve_path(basePath);
    findData->dir = opendir(basePath);
    if (findData->dir == NULL) {
        return -1;
    }

    findData->entry = readdir(findData->dir);
    while (findData->entry != NULL) {
        char entryPath[COMPAT_MAX_PATH];
        if (compat_makepath_s(entryPath, sizeof(entryPath), drive, dir, fileFindGetName(findData), NULL)
            && fpattern_match(findData->path, entryPath)) {
            break;
        }
        findData->entry = readdir(findData->dir);
    }

    if (findData->entry == NULL) {
        closedir(findData->dir);
        findData->dir = NULL;
        return -1;
    }
#endif

    return 0;
}

// 0x4B2838
static int db_findnext(DB_FIND_DATA* findData)
{
    if (findData == NULL) return -1;
#if defined(_WIN32)
    if (!FindNextFileA(findData->hFind, &(findData->ffd))) {
        return -1;
    }
#else
    if (findData->dir == NULL) return -1;
    char drive[COMPAT_MAX_DRIVE];
    char dir[COMPAT_MAX_DIR];
    if (!compat_splitpath_s(findData->path, drive, sizeof(drive), dir, sizeof(dir), NULL, 0, NULL, 0)) {
        return -1;
    }

    findData->entry = readdir(findData->dir);
    while (findData->entry != NULL) {
        char entryPath[COMPAT_MAX_PATH];
        if (compat_makepath_s(entryPath, sizeof(entryPath), drive, dir, fileFindGetName(findData), NULL)
            && fpattern_match(findData->path, entryPath)) {
            break;
        }
        findData->entry = readdir(findData->dir);
    }

    if (findData->entry == NULL) {
        closedir(findData->dir);
        findData->dir = NULL;
        return -1;
    }
#endif

    return 0;
}

// 0x4B2854
static int db_findclose(DB_FIND_DATA* findData)
{
    if (findData == NULL) return -1;
#if defined(_WIN32)
    if (!FindClose(findData->hFind)) {
        return -1;
    }
#else
    if (findData->dir != NULL) {
        int rc = closedir(findData->dir);
        findData->dir = NULL;
        findData->entry = NULL;
        if (rc != 0) return -1;
    }
#endif

    return 0;
}

// 0x4B2868
static void* internal_malloc(size_t size)
{
    db_used_malloc = true;
    return db_malloc(size);
}

// 0x4B287C
static char* internal_strdup(const char* string)
{
    if (string == NULL) return NULL;
    db_used_malloc = true;
    return db_strdup(string);
}

// 0x4B2890
static void internal_free(void* ptr)
{
    db_free(ptr);
}

// 0x4B2898
static void* db_default_malloc(size_t size)
{
    return malloc(size);
}

// 0x4B28A0
static char* db_default_strdup(const char* string)
{
    return compat_strdup(string);
}

// 0x4B28A8
static void db_default_free(void* ptr)
{
    free(ptr);
}


// 0x4B28B0
// Loads the next type-64 chunk into the 16 KiB buffer. Returns false when
// no (more) valid chunk data is available; buffer_length then reflects
// exactly how many valid bytes the buffer holds.
static bool db_preload_buffer(DB_FILE* stream)
{
    if (!db_stream_is_open(stream) || (stream->flags & 0x8) == 0
        || (stream->flags & 0xF0) != 64 || stream->field_1C == NULL
        || stream->database->stream == NULL) {
        return false;
    }
    long available = (long)stream->buffer_length - (long)(stream->field_20 - stream->field_1C);
    if (available > 0) return true;
    if (stream->field_10 <= 0) {
        stream->buffer_length = 0;
        stream->field_20 = stream->field_1C;
        return false;
    }
    if (fseek(stream->database->stream, stream->field_18, SEEK_SET) != 0) {
        stream->buffer_length = 0;
        stream->field_20 = stream->field_1C;
        return false;
    }
    unsigned short chunkHeader;
    if (fread_short(stream->database->stream, &chunkHeader) != 0) {
        stream->buffer_length = 0;
        stream->field_20 = stream->field_1C;
        return false;
    }
    if (stream->compressed_remaining >= 0) {
        if (stream->compressed_remaining < 2) {
            stream->buffer_length = 0;
            stream->field_20 = stream->field_1C;
            return false;
        }
        stream->compressed_remaining -= 2;
    }
    int chunkLength = chunkHeader & 0x7FFF;
    bool ok = false;
    int produced = 0;
    if (chunkLength == 0 || (stream->compressed_remaining >= 0 && chunkLength > stream->compressed_remaining)) {
        ok = false;
    } else if ((chunkHeader & 0x8000) != 0) {
        if (chunkLength <= 0x4000) {
            size_t bytesRead = fread(stream->field_1C, 1, (size_t)chunkLength, stream->database->stream);
            produced = (int)bytesRead;
            ok = bytesRead == (size_t)chunkLength;
        }
        if (stream->compressed_remaining >= 0) stream->compressed_remaining -= chunkLength;
    } else {
        produced = lzss_decode_to_buf(stream->database->stream, stream->field_1C,
            (unsigned int)chunkLength, 0x4000);
        ok = produced > 0;
        if (!ok) produced = 0;
        if (stream->compressed_remaining >= 0) stream->compressed_remaining -= chunkLength;
    }
    stream->buffer_length = produced;
    stream->field_20 = stream->field_1C;
    long pos = ftell(stream->database->stream);
    if (pos >= 0) stream->field_18 = (int)pos;
    return ok && produced > 0;
}

static int fread_short(FILE* stream, unsigned short* s)
{
    if (stream == NULL || s == NULL) return -1;
    int high;
    int low;

    high = fgetc(stream);
    if (high == -1) {
        return -1;
    }

    low = fgetc(stream);
    if (low == -1) {
        return -1;
    }

    *s = (low & 0xFF) | (high << 8);

    return 0;
}

static inline bool fileFindIsDirectory(DB_FIND_DATA* findData)
{
    if (findData == NULL) return false;
#if !defined(_WIN32) && !defined(__WATCOMC__)
    if (findData->entry == NULL) return false;
#endif
#if defined(_WIN32)
    return (findData->ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#elif defined(__WATCOMC__)
    return (findData->entry->d_attr & _A_SUBDIR) != 0;
#else
    return findData->entry->d_type == DT_DIR;
#endif
}

static inline char* fileFindGetName(DB_FIND_DATA* findData)
{
    if (findData == NULL) return NULL;
#if defined(_WIN32)
    return findData->ffd.cFileName;
#else
    return findData->entry != NULL ? findData->entry->d_name : NULL;
#endif
}

int db_freadUInt8(DB_FILE* stream, unsigned char* valuePtr)
{
    if (valuePtr == NULL) return -1;
    int value = db_fgetc(stream);
    if (value == -1) {
        return -1;
    }

    *valuePtr = static_cast<unsigned char>(value);

    return 0;
}

int db_freadInt8(DB_FILE* stream, char* valuePtr)
{
    if (valuePtr == NULL) return -1;
    unsigned char value;
    if (db_freadUInt8(stream, &value) == -1) {
        return -1;
    }

    *valuePtr = static_cast<char>(value);

    return 0;
}

int db_freadUInt16(DB_FILE* stream, unsigned short* valuePtr)
{
    if (valuePtr == NULL) return -1;
    return db_freadShort(stream, valuePtr);
}

int db_freadInt16(DB_FILE* stream, short* valuePtr)
{
    if (valuePtr == NULL) return -1;
    unsigned short value;
    if (db_freadUInt16(stream, &value) == -1) {
        return -1;
    }

    *valuePtr = static_cast<short>(value);

    return 0;
}

int db_freadUInt32(DB_FILE* stream, unsigned int* valuePtr)
{
    if (valuePtr == NULL) return -1;
    int value;
    if (db_freadInt(stream, &value) == -1) {
        return -1;
    }

    *valuePtr = static_cast<unsigned int>(value);

    return 0;
}

int db_freadInt32(DB_FILE* stream, int* valuePtr)
{
    if (valuePtr == NULL) return -1;
    unsigned int value;
    if (db_freadUInt32(stream, &value) == -1) {
        return -1;
    }

    *valuePtr = static_cast<int>(value);

    return 0;
}

int db_freadUInt8List(DB_FILE* stream, unsigned char* arr, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    for (int index = 0; index < count; index++) {
        if (db_freadUInt8(stream, &(arr[index])) == -1) {
            return -1;
        }
    }

    return 0;
}

int db_freadInt8List(DB_FILE* stream, char* arr, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    for (int index = 0; index < count; index++) {
        if (db_freadInt8(stream, &(arr[index])) == -1) {
            return -1;
        }
    }

    return 0;
}

int db_freadInt16List(DB_FILE* stream, short* arr, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    for (int index = 0; index < count; index++) {
        if (db_freadInt16(stream, &(arr[index])) == -1) {
            return -1;
        }
    }

    return 0;
}

int db_freadInt32List(DB_FILE* stream, int* arr, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    for (int index = 0; index < count; index++) {
        if (db_freadInt32(stream, &(arr[index])) == -1) {
            return -1;
        }
    }

    return 0;
}

int db_freadBool(DB_FILE* stream, bool* valuePtr)
{
    if (valuePtr == NULL) return -1;
    int value;
    if (db_freadInt32(stream, &value) == -1) {
        return -1;
    }

    *valuePtr = (value != 0);

    return 0;
}

int db_fwriteUInt8(DB_FILE* stream, unsigned char value)
{
    return db_fputc(static_cast<int>(value), stream);
}

int db_fwriteInt8(DB_FILE* stream, char value)
{
    return db_fwriteUInt8(stream, static_cast<unsigned char>(value));
}

int db_fwriteUInt16(DB_FILE* stream, unsigned short value)
{
    return db_fwriteShort(stream, value);
}

int db_fwriteInt16(DB_FILE* stream, short value)
{
    return db_fwriteUInt16(stream, static_cast<unsigned short>(value));
}

int db_fwriteUInt32(DB_FILE* stream, unsigned int value)
{
    return db_fwriteInt(stream, static_cast<int>(value));
}

int db_fwriteInt32(DB_FILE* stream, int value)
{
    return db_fwriteUInt32(stream, static_cast<unsigned int>(value));
}

int db_fwriteUInt8List(DB_FILE* stream, unsigned char* arr, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    for (int index = 0; index < count; index++) {
        if (db_fwriteUInt8(stream, arr[index]) == -1) {
            return -1;
        }
    }

    return 0;
}

int db_fwriteInt8List(DB_FILE* stream, char* arr, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    for (int index = 0; index < count; index++) {
        if (db_fwriteInt8(stream, arr[index]) == -1) {
            return -1;
        }
    }

    return 0;
}

int db_fwriteInt16List(DB_FILE* stream, short* arr, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    for (int index = 0; index < count; index++) {
        if (db_fwriteInt16(stream, arr[index]) == -1) {
            return -1;
        }
    }

    return 0;
}

int db_fwriteInt32List(DB_FILE* stream, int* arr, int count)
{
    if (count < 0 || (count > 0 && stream == NULL)) return -1;
    for (int index = 0; index < count; index++) {
        if (db_fwriteInt32(stream, arr[index]) == -1) {
            return -1;
        }
    }

    return 0;
}

int db_fwriteBool(DB_FILE* stream, bool value)
{
    return db_fwriteInt32(stream, value ? 1 : 0);
}

} // namespace fallout

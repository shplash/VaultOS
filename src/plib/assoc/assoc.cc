#include "plib/assoc/assoc.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "platform_compat.h"

namespace fallout {

// NOTE: I guess this marker is used as a type discriminator for implementing
// nested dictionaries. That's why every dictionary-related function starts
// with a check for this value.
#define DICTIONARY_MARKER 0xFEBAFEBA

static void* default_malloc(size_t t);
static void* default_realloc(void* p, size_t t);
static void default_free(void* p);
static int assoc_find(assoc_array* a, const char* name, int* position);
static int assoc_read_long(FILE* fp, long* theLong);
static int assoc_read_assoc_array(FILE* fp, assoc_array* a);
static int assoc_write_long(FILE* fp, long theLong);
static int assoc_write_assoc_array(FILE* fp, assoc_array* a);
static void assoc_clear_entries(assoc_array* a);

// Sanity caps for archive-controlled directory headers. Real Fallout DAT
// directories hold at most a few thousand entries; these caps are far above
// that while keeping a crafted header from forcing huge allocations.
#define ASSOC_MAX_ENTRIES 1000000
#define ASSOC_MAX_DATASIZE 1048576

// 0x51E408
static assoc_malloc_func* internal_malloc = default_malloc;

// 0x51E40C
static assoc_realloc_func* internal_realloc = default_realloc;

// 0x51E410
static assoc_free_func* internal_free = default_free;

// 0x4D9B90
static void* default_malloc(size_t t)
{
    return malloc(t);
}

// 0x4D9B98
static void* default_realloc(void* p, size_t t)
{
    return realloc(p, t);
}

// 0x4D9BA0
static void default_free(void* p)
{
    free(p);
}

// 0x4D9BA8
int assoc_init(assoc_array* a, int n, size_t datasize, assoc_func_list* assoc_funcs)
{
    if (a == NULL || n < 0 || n > ASSOC_MAX_ENTRIES || datasize > ASSOC_MAX_DATASIZE) {
        return -1;
    }
    a->max = n;
    a->datasize = datasize;
    a->size = 0;

    if (assoc_funcs != NULL) {
        memcpy(&(a->load_save_funcs), assoc_funcs, sizeof(*assoc_funcs));
    } else {
        a->load_save_funcs.loadFunc = NULL;
        a->load_save_funcs.saveFunc = NULL;
        a->load_save_funcs.loadFuncDB = NULL;
        a->load_save_funcs.saveFuncDB = NULL;
        a->load_save_funcs.newLoadFunc = NULL;
    }

    int rc = 0;

    if (n != 0) {
        a->list = (assoc_pair*)internal_malloc(sizeof(*a->list) * (size_t)n);
        if (a->list != NULL) {
            memset(a->list, 0, sizeof(*a->list) * (size_t)n);
        }
        if (a->list == NULL) {
            rc = -1;
        }
    } else {
        a->list = NULL;
    }

    if (rc != -1) {
        a->init_flag = DICTIONARY_MARKER;
    } else {
        a->list = NULL;
        a->max = 0;
        a->init_flag = 0;
    }

    return rc;
}


// 0x4D9C0C
int assoc_resize(assoc_array* a, int n)
{
    if (a == NULL || a->init_flag != DICTIONARY_MARKER) return -1;
    if (n < a->size || n < 0 || n > ASSOC_MAX_ENTRIES) return -1;
    if (n == 0) {
        internal_free(a->list);
        a->list = NULL;
        a->max = 0;
        return 0;
    }
    assoc_pair* entries = (assoc_pair*)internal_realloc(a->list, sizeof(*a->list) * (size_t)n);
    if (entries == NULL) return -1;
    if (n > a->max) {
        memset(entries + a->max, 0, sizeof(*entries) * (size_t)(n - a->max));
    }
    a->max = n;
    a->list = entries;
    return 0;
}

// Frees every entry name/data and the list itself, leaving a valid empty
// array (marker and datasize/load-save funcs are preserved).
static void assoc_clear_entries(assoc_array* a)
{
    if (a->list != NULL) {
        int count = a->size;
        if (count < 0) count = 0;
        if (count > a->max) count = a->max;
        for (int index = 0; index < count; index++) {
            internal_free(a->list[index].name);
            internal_free(a->list[index].data);
        }
        internal_free(a->list);
    }
    a->list = NULL;
    a->size = 0;
    a->max = 0;
}


// 0x4D9C48
int assoc_free(assoc_array* a)
{
    if (a == NULL || a->init_flag != DICTIONARY_MARKER) return -1;
    assoc_clear_entries(a);
    memset(a, 0, sizeof(*a));
    return 0;
}


// Finds index for the given key. Returns 0 if found, otherwise -1 with
// [position] set to the insertion point.
//
// 0x4D9CC4
static int assoc_find(assoc_array* a, const char* name, int* position)
{
    if (a == NULL || name == NULL || position == NULL || a->init_flag != DICTIONARY_MARKER) return -1;
    if (a->size <= 0 || a->list == NULL) {
        *position = 0;
        return -1;
    }
    int size = a->size;
    if (size > a->max) size = a->max;
    int l = 0;
    int r = size;
    while (l < r) {
        int mid = l + (r - l) / 2;
        const char* midName = a->list[mid].name;
        int cmp = midName != NULL ? compat_stricmp(name, midName) : 1;
        if (cmp == 0) {
            *position = mid;
            return 0;
        }
        if (cmp > 0) l = mid + 1;
        else r = mid;
    }
    *position = l;
    return -1;
}

int assoc_search(assoc_array* a, const char* name)
{
    if (a == NULL || name == NULL || a->init_flag != DICTIONARY_MARKER) {
        return -1;
    }

    int index;
    if (assoc_find(a, name, &index) != 0) {
        return -1;
    }

    return index;
}

// Adds key-value pair to the dictionary if the specified key is not already
// present.
//
// Returns 0 on success, or -1 on any error (including key already exists
// error).
//
// 0x4D9D88
int assoc_insert(assoc_array* a, const char* name, const void* data)
{
    if (a == NULL || name == NULL || a->init_flag != DICTIONARY_MARKER) {
        return -1;
    }
    if (a->size < 0 || a->max < a->size || (a->max > 0 && a->list == NULL)) {
        return -1;
    }
    // A value slot must never be left NULL when datasize says data exists:
    // consumers (e.g. db_find_dir_entry) dereference it unconditionally.
    if (a->datasize != 0 && data == NULL) {
        return -1;
    }

    int newElementIndex;
    if (assoc_find(a, name, &newElementIndex) == 0) {
        // Element for this key is already exists.
        return -1;
    }

    if (a->size == a->max) {
        if (a->max >= ASSOC_MAX_ENTRIES) return -1;
        int newMax = a->max + 1;
        newMax = newMax <= ASSOC_MAX_ENTRIES / 2 ? newMax * 2 : ASSOC_MAX_ENTRIES;
        if (assoc_resize(a, newMax) == -1) return -1;
    }

    // Make a copy of the key.
    char* keyCopy = (char*)internal_malloc(strlen(name) + 1);
    if (keyCopy == NULL) {
        return -1;
    }

    strcpy(keyCopy, name);

    // Make a copy of the value.
    void* valueCopy = NULL;
    if (data != NULL && a->datasize != 0) {
        valueCopy = internal_malloc(a->datasize);
        if (valueCopy == NULL) {
            internal_free(keyCopy);
            return -1;
        }
    }

    if (valueCopy != NULL && a->datasize != 0) {
        memcpy(valueCopy, data, a->datasize);
    }

    // Starting at the end of entries array loop backwards and move entries down
    // one by one until we reach insertion point.
    for (int index = a->size; index > newElementIndex; index--) {
        assoc_pair* src = &(a->list[index - 1]);
        assoc_pair* dest = &(a->list[index]);
        memcpy(dest, src, sizeof(*a->list));
    }

    assoc_pair* entry = &(a->list[newElementIndex]);
    entry->name = keyCopy;
    entry->data = valueCopy;

    a->size++;

    return 0;
}

// Removes key-value pair from the dictionary if specified key is present in
// the dictionary.
//
// Returns 0 on success, -1 on any error (including key not present error).
//
// 0x4D9EE8
int assoc_delete(assoc_array* a, const char* name)
{
    if (a == NULL || name == NULL || a->init_flag != DICTIONARY_MARKER || a->list == NULL) {
        return -1;
    }

    int indexToRemove;
    if (assoc_find(a, name, &indexToRemove) == -1) {
        return -1;
    }

    assoc_pair* entry = &(a->list[indexToRemove]);

    // Free key and value (which are copies).
    internal_free(entry->name);
    if (entry->data != NULL) {
        internal_free(entry->data);
    }

    a->size--;

    // Starting from the index of the entry we've just removed, loop thru the
    // remaining of the array and move entries up one by one.
    for (int index = indexToRemove; index < a->size; index++) {
        assoc_pair* src = &(a->list[index + 1]);
        assoc_pair* dest = &(a->list[index]);
        memcpy(dest, src, sizeof(*a->list));
    }

    return 0;
}

// NOTE: Unused.
//

// NOTE: Unused.
//
// 0x4D9F84
int assoc_copy(assoc_array* dst, assoc_array* src)
{
    if (dst == NULL || src == NULL || src->init_flag != DICTIONARY_MARKER) return -1;
    if (assoc_init(dst, src->max, src->datasize, &(src->load_save_funcs)) != 0) return -1;
    for (int index = 0; index < src->size; index++) {
        assoc_pair* entry = &(src->list[index]);
        if (assoc_insert(dst, entry->name, entry->data) == -1) {
            assoc_free(dst);
            return -1;
        }
    }
    return 0;
}

static int assoc_read_long(FILE* fp, long* theLong)
{
    int c;
    uint32_t temp;

    c = fgetc(fp);
    if (c == -1) {
        return -1;
    }

    temp = (c & 0xFF);

    c = fgetc(fp);
    if (c == -1) {
        return -1;
    }

    temp = (temp << 8) | (c & 0xFF);

    c = fgetc(fp);
    if (c == -1) {
        return -1;
    }

    temp = (temp << 8) | (c & 0xFF);

    c = fgetc(fp);
    if (c == -1) {
        return -1;
    }

    temp = (temp << 8) | (c & 0xFF);

    *theLong = (long)(int32_t)temp;

    return 0;
}

// NOTE: Unused.
//

// NOTE: Unused.
//
// 0x4DA0F4
static int assoc_read_assoc_array(FILE* fp, assoc_array* a)
{
    long size;
    long max;
    long datasize;
    long unused;
    if (assoc_read_long(fp, &size) != 0) return -1;
    if (assoc_read_long(fp, &max) != 0) return -1;
    if (assoc_read_long(fp, &datasize) != 0) return -1;
    // NOTE: original code reads `a->list` pointer which is meaningless.
    if (assoc_read_long(fp, &unused) != 0) return -1;
    if (size < 0 || max < size || max > ASSOC_MAX_ENTRIES) return -1;
    if (datasize < 0 || datasize > ASSOC_MAX_DATASIZE) return -1;
    a->size = (int)size;
    a->max = (int)max;
    a->datasize = (size_t)datasize;
    return 0;
}


// NOTE: Unused.
//
// 0x4DA158
int assoc_load(FILE* fp, assoc_array* a, int flags)
{
    if (fp == NULL || a == NULL || a->init_flag != DICTIONARY_MARKER) return -1;

    // The datasize the caller initialized with is the expected value size
    // (e.g. sizeof(dir_entry) for DAT subdirectories). A header claiming
    // anything else - including zero, which used to leave every data
    // pointer NULL for later dereference - is rejected. Callers expecting
    // no value data initialize with 0 (DAT root); their on-disk datasize
    // is still capped and consumed.
    size_t expectedDatasize = a->datasize;
    assoc_clear_entries(a);
    a->datasize = expectedDatasize;

    if (assoc_read_assoc_array(fp, a) != 0
        || (expectedDatasize != 0 && a->datasize != expectedDatasize)) {
        a->size = 0;
        a->max = 0;
        a->list = NULL;
        a->datasize = expectedDatasize;
        return -1;
    }

    if (a->max == 0) {
        a->list = NULL;
        return 0;
    }

    a->list = (assoc_pair*)internal_malloc(sizeof(*a->list) * (size_t)a->max);
    if (a->list == NULL) {
        a->size = 0;
        a->max = 0;
        a->datasize = expectedDatasize;
        return -1;
    }
    memset(a->list, 0, sizeof(*a->list) * (size_t)a->max);

    for (int index = 0; index < a->size; index++) {
        assoc_pair* entry = &(a->list[index]);
        int keyLength = fgetc(fp);
        if (keyLength == EOF) goto fail;
        entry->name = (char*)internal_malloc((size_t)keyLength + 1);
        if (entry->name == NULL) goto fail;
        if (keyLength > 0 && fread(entry->name, 1, (size_t)keyLength, fp) != (size_t)keyLength) goto fail;
        entry->name[keyLength] = '\0';
        if (strlen(entry->name) != (size_t)keyLength) goto fail;

        if (a->datasize != 0) {
            entry->data = internal_malloc(a->datasize);
            if (entry->data == NULL) goto fail;
            memset(entry->data, 0, a->datasize);
            if (a->load_save_funcs.loadFunc != NULL) {
                if (a->load_save_funcs.loadFunc(fp, entry->data, a->datasize, flags) != 0) goto fail;
            } else if (fread(entry->data, 1, a->datasize, fp) != a->datasize) {
                goto fail;
            }
        }
    }
    return 0;

fail:
    assoc_clear_entries(a);
    a->datasize = expectedDatasize;
    return -1;
}

static int assoc_write_long(FILE* fp, long theLong)
{
    if (fputc((theLong >> 24) & 0xFF, fp) == -1) return -1;
    if (fputc((theLong >> 16) & 0xFF, fp) == -1) return -1;
    if (fputc((theLong >> 8) & 0xFF, fp) == -1) return -1;
    if (fputc(theLong & 0xFF, fp) == -1) return -1;

    return 0;
}

// NOTE: Unused.
//
// 0x4DA360
static int assoc_write_assoc_array(FILE* fp, assoc_array* a)
{
    if (assoc_write_long(fp, a->size) != 0) return -1;
    if (assoc_write_long(fp, a->max) != 0) return -1;
    if (assoc_write_long(fp, a->datasize) != 0) return -1;
    // NOTE: Original code writes `a->list` pointer which is meaningless.
    if (assoc_write_long(fp, 0) != 0) return -1;

    return 0;
}

// NOTE: Unused.
//
// 0x4DA3A4
int assoc_save(FILE* fp, assoc_array* a, int flags)
{
    if (fp == NULL || a == NULL || a->init_flag != DICTIONARY_MARKER) {
        return -1;
    }
    if (a->size < 0 || a->max < a->size || (a->size > 0 && a->list == NULL)) {
        return -1;
    }

    if (assoc_write_assoc_array(fp, a) != 0) {
        return -1;
    }

    for (int index = 0; index < a->size; index++) {
        assoc_pair* entry = &(a->list[index]);
        if (entry->name == NULL || strlen(entry->name) > 255) return -1;
        if (a->datasize != 0 && entry->data == NULL) return -1;
        int keyLength = strlen(entry->name);
        if (fputc(keyLength, fp) == -1) {
            return -1;
        }

        if (fputs(entry->name, fp) == -1) {
            return -1;
        }

        if (a->load_save_funcs.saveFunc != NULL) {
            if (a->datasize != 0) {
                if (a->load_save_funcs.saveFunc(fp, entry->data, a->datasize, flags) != 0) {
                    return -1;
                }
            }
        } else {
            if (a->datasize != 0) {
                if (fwrite(entry->data, a->datasize, 1, fp) != 1) {
                    return -1;
                }
            }
        }
    }

    return 0;
}

// 0x4DA498
void assoc_register_mem(assoc_malloc_func* malloc_func, assoc_realloc_func* realloc_func, assoc_free_func* free_func)
{
    if (malloc_func != NULL && realloc_func != NULL && free_func != NULL) {
        internal_malloc = malloc_func;
        internal_realloc = realloc_func;
        internal_free = free_func;
    } else {
        internal_malloc = default_malloc;
        internal_realloc = default_realloc;
        internal_free = default_free;
    }
}

} // namespace fallout

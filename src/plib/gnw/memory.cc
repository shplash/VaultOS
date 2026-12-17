#include "plib/gnw/memory.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plib/gnw/debug.h"
#include "plib/gnw/gnw.h"

namespace fallout {

// A special value that denotes a beginning of a memory block data.
#define MEMORY_BLOCK_HEADER_GUARD 0xFEEDFACE

// A special value that denotes an ending of a memory block data.
#define MEMORY_BLOCK_FOOTER_GUARD 0xBEEFCAFE

// A header of a memory block.
typedef struct MemoryBlockHeader {
    // Size of the memory block including header and footer.
    size_t size;

    // See `MEMORY_BLOCK_HEADER_GUARD`.
    int guard;
} MemoryBlockHeader;

// A footer of a memory block.
typedef struct MemoryBlockFooter {
    // See `MEMORY_BLOCK_FOOTER_GUARD`.
    int guard;
} MemoryBlockFooter;

static void* my_malloc(size_t size);
static void* my_realloc(void* ptr, size_t size);
static void my_free(void* ptr);
static void* mem_prep_block(void* block, size_t size);
static bool mem_check_block(void* block);
static bool mem_total_size(size_t size, size_t* totalPtr);

// 0x539D18
static MallocFunc* p_malloc = my_malloc;

// 0x539D1C
static ReallocFunc* p_realloc = my_realloc;

// 0x539D20
static FreeFunc* p_free = my_free;

// 0x539D24
static int num_blocks = 0;

// 0x539D28
static int max_blocks = 0;

// 0x539D2C
static size_t mem_allocated = 0;

// 0x539D30
static size_t max_allocated = 0;


// 0x4AEBE0
char* mem_strdup(const char* string)
{
    if (string == NULL) return NULL;
    size_t length = strlen(string);
    if (length == (size_t)-1) return NULL;
    char* copy = (char*)p_malloc(length + 1);
    if (copy == NULL) return NULL;
    memcpy(copy, string, length + 1);
    return copy;
}

void* mem_malloc(size_t size)
{
    return p_malloc(size);
}


static bool mem_total_size(size_t size, size_t* totalPtr)
{
    if (size == 0) size = 1;
    size_t overhead = sizeof(MemoryBlockHeader) + sizeof(MemoryBlockFooter) + sizeof(int);
    if (size > (size_t)-1 - overhead) return false;
    size_t total = size + sizeof(MemoryBlockHeader) + sizeof(MemoryBlockFooter);
    total += sizeof(int) - total % sizeof(int);
    *totalPtr = total;
    return true;
}

// 0x4AEC38
static void* my_malloc(size_t size)
{
    size_t total;
    if (!mem_total_size(size, &total)) return NULL;
    unsigned char* block = (unsigned char*)malloc(total);
    if (block == NULL) return NULL;
    void* ptr = mem_prep_block(block, total);
    num_blocks++;
    if (num_blocks > max_blocks) max_blocks = num_blocks;
    mem_allocated += total;
    if (mem_allocated > max_allocated) max_allocated = mem_allocated;
    return ptr;
}

void* mem_realloc(void* ptr, size_t size)
{
    return p_realloc(ptr, size);
}


// 0x4AECB8
static void* my_realloc(void* ptr, size_t size)
{
    if (ptr == NULL) return my_malloc(size);
    unsigned char* block = (unsigned char*)ptr - sizeof(MemoryBlockHeader);
    if (!mem_check_block(block)) return NULL;
    size_t oldSize = ((MemoryBlockHeader*)block)->size;
    if (size == 0) {
        my_free(ptr);
        return NULL;
    }
    size_t total;
    if (!mem_total_size(size, &total)) return NULL;
    unsigned char* newBlock = (unsigned char*)realloc(block, total);
    if (newBlock == NULL) {
        debug_printf("%s,%u: ", __FILE__, __LINE__);
        debug_printf("Realloc failure.\n");
        return NULL;
    }
    mem_allocated = mem_allocated >= oldSize ? mem_allocated - oldSize + total : total;
    if (mem_allocated > max_allocated) max_allocated = mem_allocated;
    return mem_prep_block(newBlock, total);
}

void mem_free(void* ptr)
{
    p_free(ptr);
}


// 0x4AED8C
static void my_free(void* ptr)
{
    if (ptr == NULL) return;
    void* block = (unsigned char*)ptr - sizeof(MemoryBlockHeader);
    if (!mem_check_block(block)) return;
    MemoryBlockHeader* header = (MemoryBlockHeader*)block;
    size_t size = header->size;
    header->guard = 0;
    mem_allocated = mem_allocated >= size ? mem_allocated - size : 0;
    if (num_blocks > 0) num_blocks--;
    free(block);
}

void mem_check()
{
    if (p_malloc == my_malloc) {
        debug_printf("Current memory allocated: %6d blocks, %9u bytes total\n", num_blocks, mem_allocated);
        debug_printf("Max memory allocated:     %6d blocks, %9u bytes total\n", max_blocks, max_allocated);
    }
}

// 0x4AEE08
void mem_register_func(MallocFunc* mallocFunc, ReallocFunc* reallocFunc, FreeFunc* freeFunc)
{
    if (!GNW_win_init_flag) {
        if (mallocFunc != NULL && reallocFunc != NULL && freeFunc != NULL) {
            p_malloc = mallocFunc;
            p_realloc = reallocFunc;
            p_free = freeFunc;
        } else {
            p_malloc = my_malloc;
            p_realloc = my_realloc;
            p_free = my_free;
        }
    }
}

// 0x4AEE24
static void* mem_prep_block(void* block, size_t size)
{
    MemoryBlockHeader* header;
    MemoryBlockFooter* footer;

    header = (MemoryBlockHeader*)block;
    header->guard = MEMORY_BLOCK_HEADER_GUARD;
    header->size = size;

    footer = (MemoryBlockFooter*)((unsigned char*)block + size - sizeof(*footer));
    footer->guard = MEMORY_BLOCK_FOOTER_GUARD;

    return (unsigned char*)block + sizeof(*header);
}

// 0x4AEE44
static bool mem_check_block(void* block)
{
    MemoryBlockHeader* header = (MemoryBlockHeader*)block;
    if (header->guard != (int)MEMORY_BLOCK_HEADER_GUARD) {
        debug_printf("Memory header stomped.\n");
        return false;
    }
    size_t minimum = sizeof(MemoryBlockHeader) + sizeof(MemoryBlockFooter);
    if (header->size < minimum || header->size % sizeof(int) != 0
        || header->size > mem_allocated) {
        debug_printf("Memory block size corrupted.\n");
        return false;
    }
    MemoryBlockFooter* footer = (MemoryBlockFooter*)((unsigned char*)block + header->size - sizeof(MemoryBlockFooter));
    if (footer->guard != (int)MEMORY_BLOCK_FOOTER_GUARD) {
        debug_printf("Memory footer stomped.\n");
        return false;
    }
    return true;
}

} // namespace fallout

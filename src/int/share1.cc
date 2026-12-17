#include "int/share1.h"

#include <stdlib.h>
#include <string.h>

#include "plib/db/db.h"

namespace fallout {

static int compare(const void* a1, const void* a2);

// 0x4980C0
static int compare(const void* a1, const void* a2)
{
    const char* v1 = a1 != NULL ? *(const char**)a1 : NULL;
    const char* v2 = a2 != NULL ? *(const char**)a2 : NULL;
    return strcmp(v1 != NULL ? v1 : "", v2 != NULL ? v2 : "");
}

// 0x498114
char** getFileList(const char* pattern, int* fileNameListLengthPtr)
{
    if (fileNameListLengthPtr != NULL) {
        *fileNameListLengthPtr = 0;
    }
    if (pattern == NULL || fileNameListLengthPtr == NULL) {
        return NULL;
    }
    char** fileNameList = NULL;
    int fileNameListLength = db_get_file_list(pattern, &fileNameList, NULL, 0);
    if (fileNameListLength <= 0 || fileNameList == NULL) {
        return NULL;
    }
    *fileNameListLengthPtr = fileNameListLength;

    qsort(fileNameList, fileNameListLength, sizeof(*fileNameList), compare);

    return fileNameList;
}

// 0x49814C
void freeFileList(char** fileList)
{
    if (fileList != NULL) {
        db_free_file_list(&fileList, NULL);
    }
}

} // namespace fallout

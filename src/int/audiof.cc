#include "int/audiof.h"

#include <limits.h>
#include <stdio.h>
#include <stdio.h>
#include <string.h>

#include <adecode/adecode.h>

#include "int/memdbg.h"
#include "int/sound.h"
#include "platform_compat.h"
#include "plib/gnw/debug.h"

namespace fallout {

typedef enum AudioFileFlags {
    AUDIO_FILE_IN_USE = 0x01,
    AUDIO_FILE_COMPRESSED = 0x02,
} AudioFileFlags;

typedef struct AudioFile {
    int flags;
    FILE* stream;
    AudioDecoder* audioDecoder;
    int fileSize;
    int sampleRate;
    int channels;
    int position;
} AudioFile;

static bool defaultCompressionFunc(char* filePath);
static unsigned int decodeRead(void* stream, void* buffer, unsigned int size);

// 0x4FEC04
static AudioFileQueryCompressedFunc* queryCompressedFunc = defaultCompressionFunc;

// 0x56B870
static AudioFile* audiof;

// 0x56B874
static int numAudiof;

// 0x419E90
static bool defaultCompressionFunc(char* filePath)
{
    if (filePath == NULL) {
        return false;
    }
    char* pch = strrchr(filePath, '.');
    if (pch != NULL && strlen(pch) >= 4) {
        memcpy(pch + 1, "raw", 4);
    }

    return false;
}

// 0x419EB0
static unsigned int decodeRead(void* stream, void* buffer, unsigned int size)
{
    return fread(buffer, 1, size, (FILE*)stream);
}

static AudioFile* getAudioFile(int fileHandle)
{
    if (audiof == NULL || fileHandle < 1 || fileHandle > numAudiof) {
        return NULL;
    }
    AudioFile* audioFile = &(audiof[fileHandle - 1]);
    return (audioFile->flags & AUDIO_FILE_IN_USE) != 0 ? audioFile : NULL;
}

// 0x419ECC
int audiofOpen(const char* fname, int flags)
{
    if (fname == NULL || fname[0] == '\0' || strlen(fname) >= COMPAT_MAX_PATH) {
        return -1;
    }
    char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "%s", fname);

    int compression;
    if (queryCompressedFunc(path)) {
        compression = 2;
    } else {
        compression = 0;
    }

    char mode[4];
    memset(mode, '\0', 4);

    // NOTE: Original implementation is slightly different, it uses separate
    // variable to track index where to set 't' and 'b'.
    char* pm = mode;
    if (flags & 0x01) {
        *pm++ = 'w';
    } else if (flags & 0x02) {
        *pm++ = 'w';
        *pm++ = '+';
    } else {
        *pm++ = 'r';
    }

    if (flags & 0x0100) {
        *pm++ = 't';
    } else if (flags & 0x0200) {
        *pm++ = 'b';
    }

    FILE* stream = compat_fopen(path, mode);
    if (stream == NULL) {
        return -1;
    }

    int index;
    for (index = 0; index < numAudiof; index++) {
        if ((audiof[index].flags & AUDIO_FILE_IN_USE) == 0) {
            break;
        }
    }

    if (index == numAudiof) {
        if (audiof != NULL) {
            audiof = (AudioFile*)myrealloc(audiof, sizeof(*audiof) * (numAudiof + 1), __FILE__, __LINE__); // "..\int\audiof.c", 206
        } else {
            audiof = (AudioFile*)mymalloc(sizeof(*audiof), __FILE__, __LINE__); // "..\int\audiof.c", 208
        }
        numAudiof++;
    }

    AudioFile* audioFile = &(audiof[index]);
    memset(audioFile, 0, sizeof(*audioFile));
    audioFile->flags = AUDIO_FILE_IN_USE;
    audioFile->stream = stream;

    if (compression == 2) {
        audioFile->flags |= AUDIO_FILE_COMPRESSED;
        audioFile->audioDecoder = Create_AudioDecoder(decodeRead, audioFile->stream, &(audioFile->channels), &(audioFile->sampleRate), &(audioFile->fileSize));
        if (audioFile->fileSize < 0 || audioFile->fileSize > INT_MAX / 2
            || audioFile->channels < 1 || audioFile->channels > 8
            || audioFile->sampleRate <= 0) {
            if (audioFile->audioDecoder != NULL) {
                AudioDecoder_Close(audioFile->audioDecoder);
            }
            fclose(stream);
            memset(audioFile, 0, sizeof(*audioFile));
            return -1;
        }
        audioFile->fileSize *= 2;
    } else {
        audioFile->fileSize = getFileSize(stream);
    }

    if (audioFile->fileSize < 0) {
        audioFile->fileSize = 0;
    }
    audioFile->position = 0;

    return index + 1;
}

int audiofCloseFile(int fileHandle)
{
    AudioFile* audioFile = getAudioFile(fileHandle);
    if (audioFile == NULL) {
        return -1;
    }
    if ((audioFile->flags & AUDIO_FILE_COMPRESSED) != 0
        && audioFile->audioDecoder != NULL) {
        AudioDecoder_Close(audioFile->audioDecoder);
    }
    if (audioFile->stream != NULL) {
        fclose(audioFile->stream);
    }
    memset(audioFile, 0, sizeof(*audioFile));
    return 0;
}

int audiofRead(int fileHandle, void* buffer, unsigned int size)
{
    AudioFile* audioFile = getAudioFile(fileHandle);
    if (audioFile == NULL || (buffer == NULL && size != 0)) {
        return -1;
    }
    if (size > (unsigned int)INT_MAX) {
        size = (unsigned int)INT_MAX;
    }
    int bytesRead;
    if ((audioFile->flags & AUDIO_FILE_COMPRESSED) != 0) {
        if (audioFile->audioDecoder == NULL) {
            return -1;
        }
        bytesRead = AudioDecoder_Read(audioFile->audioDecoder, buffer, (int)size);
    } else {
        if (audioFile->stream == NULL) {
            return -1;
        }
        bytesRead = fread(buffer, 1, size, audioFile->stream);
    }
    if (bytesRead < 0) {
        bytesRead = 0;
    }
    if (bytesRead > (int)size) {
        bytesRead = (int)size;
    }
    if (audioFile->position > INT_MAX - bytesRead) {
        audioFile->position = INT_MAX;
    } else {
        audioFile->position += bytesRead;
    }
    return bytesRead;
}

long audiofSeek(int fileHandle, long offset, int origin)
{
    AudioFile* audioFile = getAudioFile(fileHandle);
    if (audioFile == NULL) {
        return -1;
    }

    long long target;
    switch (origin) {
    case SEEK_SET:
        target = offset;
        break;
    case SEEK_CUR:
        target = (long long)audioFile->position + offset;
        break;
    case SEEK_END:
        target = (long long)audioFile->fileSize + offset;
        break;
    default:
        return -1;
    }
    if (target < 0) {
        target = 0;
    }
    if (target > audioFile->fileSize) {
        target = audioFile->fileSize;
    }
    int pos = (int)target;

    if ((audioFile->flags & AUDIO_FILE_COMPRESSED) == 0) {
        if (audioFile->stream == NULL || fseek(audioFile->stream, pos, SEEK_SET) != 0) {
            return -1;
        }
        audioFile->position = pos;
        return pos;
    }

    if (pos < audioFile->position) {
        if (audioFile->audioDecoder != NULL) {
            AudioDecoder_Close(audioFile->audioDecoder);
            audioFile->audioDecoder = NULL;
        }
        fseek(audioFile->stream, 0, SEEK_SET);
        audioFile->audioDecoder = Create_AudioDecoder(decodeRead, audioFile->stream,
            &(audioFile->channels), &(audioFile->sampleRate), &(audioFile->fileSize));
        audioFile->position = 0;
        if (audioFile->audioDecoder == NULL || audioFile->fileSize < 0
            || audioFile->fileSize > INT_MAX / 2) {
            audioFile->fileSize = 0;
            return -1;
        }
        audioFile->fileSize *= 2;
        if (pos > audioFile->fileSize) {
            pos = audioFile->fileSize;
        }
    }

    // Skip forward by decoding/discarding. The remaining count is
    // pos - position (the original had it backwards, passing a negative
    // length as a huge unsigned into a 1KB buffer; C12).
    int remaining = pos - audioFile->position;
    if (remaining > 0) {
        unsigned char* buf = (unsigned char*)mymalloc(4096, __FILE__, __LINE__);
        while (remaining > 0) {
            int chunk = remaining > 4096 ? 4096 : remaining;
            int bytesRead = audiofRead(fileHandle, buf, chunk);
            if (bytesRead <= 0) {
                break;
            }
            remaining -= bytesRead;
        }
        myfree(buf, __FILE__, __LINE__);
    }
    return audioFile->position;
}

long audiofFileSize(int fileHandle)
{
    AudioFile* audioFile = getAudioFile(fileHandle);
    return audioFile != NULL ? audioFile->fileSize : -1;
}

long audiofTell(int fileHandle)
{
    AudioFile* audioFile = getAudioFile(fileHandle);
    return audioFile != NULL ? audioFile->position : -1;
}

int audiofWrite(int handle, const void* buf, unsigned int size)
{
    (void)handle;
    (void)buf;
    (void)size;
    debug_printf("audiofWrite shouldn't be ever called\n");
    return 0;
}

int initAudiof(AudioFileQueryCompressedFunc* isCompressedProc)
{
    audiofClose();
    queryCompressedFunc = isCompressedProc != NULL ? isCompressedProc : defaultCompressionFunc;
    return soundSetDefaultFileIO(audiofOpen, audiofCloseFile, audiofRead, audiofWrite, audiofSeek, audiofTell, audiofFileSize);
}

void audiofClose()
{
    if (audiof != NULL) {
        for (int index = 0; index < numAudiof; index++) {
            if ((audiof[index].flags & AUDIO_FILE_IN_USE) != 0) {
                audiofCloseFile(index + 1);
            }
        }
        myfree(audiof, __FILE__, __LINE__);
    }
    numAudiof = 0;
    audiof = NULL;
}

} // namespace fallout

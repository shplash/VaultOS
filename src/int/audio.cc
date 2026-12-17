#include "int/audio.h"

#include <limits.h>
#include <stdio.h>
#include <stdio.h>
#include <string.h>

#include <adecode/adecode.h>

#include "int/memdbg.h"
#include "int/sound.h"
#include "plib/db/db.h"
#include "plib/gnw/debug.h"

namespace fallout {

typedef enum AudioFlags {
    AUDIO_FILE_IN_USE = 0x01,
    AUDIO_FILE_COMPRESSED = 0x02,
} AudioFlags;

typedef struct Audio {
    int flags;
    DB_FILE* stream;
    AudioDecoder* audioDecoder;
    int fileSize;
    int sampleRate;
    int channels;
    int position;
} Audio;

static bool defaultCompressionFunc(char* filePath);
static unsigned int decodeRead(void* stream, void* buf, unsigned int size);

// 0x4FEC00
static AudioQueryCompressedFunc* queryCompressedFunc = defaultCompressionFunc;

// 0x56B860
static int numAudio;

// 0x56B864
static Audio* audio;

// 0x4198F0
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

// 0x419910
static unsigned int decodeRead(void* stream, void* buffer, unsigned int size)
{
    return db_fread(buffer, 1, size, (DB_FILE*)stream);
}

static Audio* getAudioFile(int fileHandle)
{
    if (audio == NULL || fileHandle < 1 || fileHandle > numAudio) {
        return NULL;
    }
    Audio* audioFile = &(audio[fileHandle - 1]);
    return (audioFile->flags & AUDIO_FILE_IN_USE) != 0 ? audioFile : NULL;
}

// 0x41992C
int audioOpen(const char* fname, int flags)
{
    if (fname == NULL || fname[0] == '\0' || strlen(fname) >= 80) {
        return -1;
    }
    char path[80];
    snprintf(path, sizeof(path), "%s", fname);

    int compression;
    if (queryCompressedFunc(path)) {
        compression = 2;
    } else {
        compression = 0;
    }

    char mode[4];
    memset(mode, 0, 4);

    // NOTE: Original implementation is slightly different, it uses separate
    // variable to track index where to set 't' and 'b'.
    char* pm = mode;
    if (flags & 1) {
        *pm++ = 'w';
    } else if (flags & 2) {
        *pm++ = 'w';
        *pm++ = '+';
    } else {
        *pm++ = 'r';
    }

    if (flags & 0x100) {
        *pm++ = 't';
    } else if (flags & 0x200) {
        *pm++ = 'b';
    }

    DB_FILE* stream = db_fopen(path, mode);
    if (stream == NULL) {
        debug_printf("AudioOpen: Couldn't open %s for read\n", path);
        return -1;
    }

    int index;
    for (index = 0; index < numAudio; index++) {
        if ((audio[index].flags & AUDIO_FILE_IN_USE) == 0) {
            break;
        }
    }

    if (index == numAudio) {
        if (audio != NULL) {
            audio = (Audio*)myrealloc(audio, sizeof(*audio) * (numAudio + 1), __FILE__, __LINE__); // "..\int\audio.c", 216
        } else {
            audio = (Audio*)mymalloc(sizeof(*audio), __FILE__, __LINE__); // "..\int\audio.c", 218
        }
        numAudio++;
    }

    Audio* audioFile = &(audio[index]);
    memset(audioFile, 0, sizeof(*audioFile));
    audioFile->flags = AUDIO_FILE_IN_USE;
    audioFile->stream = stream;

    if (compression == 2) {
        audioFile->flags |= AUDIO_FILE_COMPRESSED;
        audioFile->audioDecoder = Create_AudioDecoder(decodeRead, audioFile->stream, &(audioFile->channels), &(audioFile->sampleRate), &(audioFile->fileSize));

        if (audioFile->audioDecoder == NULL) {
            debug_printf("AudioOpen: Couldn't decode %s\n", path);
            db_fclose(stream);
            memset(audioFile, 0, sizeof(Audio));
            return -1;
        }

        if (audioFile->fileSize < 0 || audioFile->fileSize > INT_MAX / 2
            || audioFile->channels < 1 || audioFile->channels > 8
            || audioFile->sampleRate <= 0) {
            if (audioFile->audioDecoder != NULL) {
                AudioDecoder_Close(audioFile->audioDecoder);
            }
            db_fclose(stream);
            memset(audioFile, 0, sizeof(*audioFile));
            return -1;
        }
        audioFile->fileSize *= 2;
    } else {
        audioFile->fileSize = db_filelength(stream);
    }

    if (audioFile->fileSize < 0) {
        audioFile->fileSize = 0;
    }
    audioFile->position = 0;

    return index + 1;
}

int audioCloseFile(int fileHandle)
{
    Audio* audioFile = getAudioFile(fileHandle);
    if (audioFile == NULL) {
        return -1;
    }
    if ((audioFile->flags & AUDIO_FILE_COMPRESSED) != 0
        && audioFile->audioDecoder != NULL) {
        AudioDecoder_Close(audioFile->audioDecoder);
    }
    if (audioFile->stream != NULL) {
        db_fclose(audioFile->stream);
    }
    memset(audioFile, 0, sizeof(*audioFile));
    return 0;
}

int audioRead(int fileHandle, void* buffer, unsigned int size)
{
    Audio* audioFile = getAudioFile(fileHandle);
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
        bytesRead = db_fread(buffer, 1, size, audioFile->stream);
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

long audioSeek(int fileHandle, long offset, int origin)
{
    Audio* audioFile = getAudioFile(fileHandle);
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
        if (audioFile->stream == NULL || db_fseek(audioFile->stream, pos, SEEK_SET) != 0) {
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
        db_fseek(audioFile->stream, 0, SEEK_SET);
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
            int bytesRead = audioRead(fileHandle, buf, chunk);
            if (bytesRead <= 0) {
                break;
            }
            remaining -= bytesRead;
        }
        myfree(buf, __FILE__, __LINE__);
    }
    return audioFile->position;
}

long audioFileSize(int fileHandle)
{
    Audio* audioFile = getAudioFile(fileHandle);
    return audioFile != NULL ? audioFile->fileSize : -1;
}

long audioTell(int fileHandle)
{
    Audio* audioFile = getAudioFile(fileHandle);
    return audioFile != NULL ? audioFile->position : -1;
}

int audioWrite(int handle, const void* buf, unsigned int size)
{
    (void)handle;
    (void)buf;
    (void)size;
    debug_printf("audioWrite shouldn't be ever called\n");
    return 0;
}

int initAudio(AudioQueryCompressedFunc* isCompressedProc)
{
    audioClose();
    queryCompressedFunc = isCompressedProc != NULL ? isCompressedProc : defaultCompressionFunc;
    return soundSetDefaultFileIO(audioOpen, audioCloseFile, audioRead, audioWrite, audioSeek, audioTell, audioFileSize);
}

void audioClose()
{
    if (audio != NULL) {
        for (int index = 0; index < numAudio; index++) {
            if ((audio[index].flags & AUDIO_FILE_IN_USE) != 0) {
                audioCloseFile(index + 1);
            }
        }
        myfree(audio, __FILE__, __LINE__);
    }
    numAudio = 0;
    audio = NULL;
}

} // namespace fallout

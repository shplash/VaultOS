#include "plib/db/lzss.h"

#include <string.h>

namespace fallout {

// Bounded LZSS decoder for DAT entries.
//
// Format (unchanged from the original decoder): a flag byte whose bits are
// consumed LSB-first; a set bit is a literal byte, a clear bit is a
// two-byte back-reference (12-bit dictionary offset, 4-bit length + 3).
// The dictionary is a 4096-byte ring pre-filled with spaces, write position
// starting at 4078. [length] is the total compressed size including flag
// bytes.
//
// Unlike the original, every input byte is checked against the claimed
// compressed length and the actual stream (EOF is an error, not a source of
// stale buffer bytes), and every output byte is checked against the
// destination capacity before it is written.

namespace {

struct LzssDecoder {
    FILE* in;
    unsigned int inputLeft;
    unsigned char ring[4096];
    int ringIndex;
    bool failed;

    void init(FILE* stream, unsigned int length)
    {
        in = stream;
        inputLeft = length;
        memset(ring, ' ', sizeof(ring));
        ringIndex = 4078;
        failed = false;
    }

    // Reads one compressed byte; -1 on truncation/EOF.
    int nextByte()
    {
        if (inputLeft == 0) {
            failed = true;
            return -1;
        }
        int ch = fgetc(in);
        if (ch == EOF) {
            failed = true;
            inputLeft = 0;
            return -1;
        }
        inputLeft--;
        return ch & 0xFF;
    }
};

} // namespace

int lzss_decode_to_buf(FILE* in, unsigned char* dest, unsigned int length, size_t capacity)
{
    if (in == NULL || (dest == NULL && capacity != 0)) {
        return -1;
    }

    LzssDecoder decoder;
    decoder.init(in, length);

    size_t produced = 0;
    while (decoder.inputLeft > 0) {
        int flags = decoder.nextByte();
        if (flags < 0) {
            return -1;
        }

        for (int bit = 0; bit < 8; bit++) {
            if (decoder.inputLeft == 0) {
                // Compressed stream ended exactly at a chunk boundary.
                break;
            }

            if ((flags & (1 << bit)) != 0) {
                int ch = decoder.nextByte();
                if (ch < 0) {
                    return -1;
                }
                if (produced >= capacity) {
                    return -1;
                }
                dest[produced++] = static_cast<unsigned char>(ch);
                decoder.ring[decoder.ringIndex] = static_cast<unsigned char>(ch);
                decoder.ringIndex = (decoder.ringIndex + 1) & 0xFFF;
            } else {
                int low = decoder.nextByte();
                int high = decoder.nextByte();
                if (low < 0 || high < 0) {
                    return -1;
                }
                int dictOffset = low | ((high & 0xF0) << 4);
                int chunkLength = (high & 0x0F) + 3;
                if (produced + static_cast<size_t>(chunkLength) > capacity) {
                    return -1;
                }
                for (int index = 0; index < chunkLength; index++) {
                    unsigned char ch = decoder.ring[(dictOffset + index) & 0xFFF];
                    dest[produced++] = ch;
                    decoder.ring[decoder.ringIndex] = ch;
                    decoder.ringIndex = (decoder.ringIndex + 1) & 0xFFF;
                }
            }
        }
    }

    if (decoder.failed) {
        return -1;
    }
    if (produced > 0x7FFFFFFF) {
        return -1;
    }
    return static_cast<int>(produced);
}

void lzss_decode_to_file(FILE* in, FILE* out, unsigned int length)
{
    if (in == NULL || out == NULL) {
        return;
    }

    LzssDecoder decoder;
    decoder.init(in, length);

    while (decoder.inputLeft > 0) {
        int flags = decoder.nextByte();
        if (flags < 0) {
            return;
        }

        for (int bit = 0; bit < 8; bit++) {
            if (decoder.inputLeft == 0) {
                break;
            }

            if ((flags & (1 << bit)) != 0) {
                int ch = decoder.nextByte();
                if (ch < 0) {
                    return;
                }
                fputc(ch, out);
                decoder.ring[decoder.ringIndex] = static_cast<unsigned char>(ch);
                decoder.ringIndex = (decoder.ringIndex + 1) & 0xFFF;
            } else {
                int low = decoder.nextByte();
                int high = decoder.nextByte();
                if (low < 0 || high < 0) {
                    return;
                }
                int dictOffset = low | ((high & 0xF0) << 4);
                int chunkLength = (high & 0x0F) + 3;
                for (int index = 0; index < chunkLength; index++) {
                    unsigned char ch = decoder.ring[(dictOffset + index) & 0xFFF];
                    fputc(ch, out);
                    decoder.ring[decoder.ringIndex] = ch;
                    decoder.ringIndex = (decoder.ringIndex + 1) & 0xFFF;
                }
            }
        }
    }
}

} // namespace fallout

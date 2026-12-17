#ifndef FALLOUT_GAME_SAFE_TEXT_H_
#define FALLOUT_GAME_SAFE_TEXT_H_

#include <stddef.h>
#include <stdio.h>
#include <string.h>

namespace fallout {

// Bounded copies for text that ultimately comes from game data files
// (.msg entries can be up to 1023 chars, script/dialog strings are
// unbounded). Valid data that fits is copied unchanged; overlong data is
// truncated and always NUL-terminated instead of overflowing the
// destination. A NULL source is treated as an empty string.
inline void bounded_copy(char* dest, size_t destSize, const char* src)
{
    if (dest == NULL || destSize == 0) {
        return;
    }
    if (src == NULL) {
        src = "";
    }
    snprintf(dest, destSize, "%s", src);
}

inline void bounded_append(char* dest, size_t destSize, const char* src)
{
    if (dest == NULL || destSize == 0) {
        return;
    }
    if (src == NULL) {
        return;
    }
    size_t length = 0;
    while (length < destSize && dest[length] != '\0') {
        length++;
    }
    if (length >= destSize) {
        // Destination was not terminated within its bounds; do not read
        // or write past it.
        dest[destSize - 1] = '\0';
        return;
    }
    snprintf(dest + length, destSize - length, "%s", src);
}

// One argument for format_message(). Message templates in valid game data
// only substitute strings and integers.
struct MessageArg {
    bool isString;
    const char* stringValue;
    int intValue;

    MessageArg(const char* value)
        : isString(true)
        , stringValue(value != NULL ? value : "")
        , intValue(0)
    {
    }

    MessageArg(char* value)
        : isString(true)
        , stringValue(value != NULL ? value : "")
        , intValue(0)
    {
    }

    MessageArg(int value)
        : isString(false)
        , stringValue("")
        , intValue(value)
    {
    }
};

// Substitute a .msg template without ever handing the template to printf
// as a format string. Only %s, %d, %i, %c and %% (with optional flags,
// width and precision, e.g. %02d) are honoured, consuming arguments in
// order exactly like the original snprintf call. Any other conversion
// (%n, %x, %s with no argument left, a trailing %, ...) is copied
// literally, so a crafted message file cannot read or write memory
// through the format string. Extra arguments are ignored, as with printf.
inline void format_message(char* dest, size_t destSize, const char* format, const MessageArg* args, size_t argsCount)
{
    if (dest == NULL || destSize == 0) {
        return;
    }
    dest[0] = '\0';
    if (format == NULL) {
        return;
    }

    size_t out = 0;
    size_t argIndex = 0;
    for (size_t i = 0; format[i] != '\0' && out + 1 < destSize; i++) {
        if (format[i] != '%') {
            dest[out++] = format[i];
            dest[out] = '\0';
            continue;
        }

        // Scan a single conversion specification: %[flags][width][.prec]conv
        size_t j = i + 1;
        while (format[j] == '-' || format[j] == '+' || format[j] == ' ' || format[j] == '#' || format[j] == '0') {
            j++;
        }
        while (format[j] >= '0' && format[j] <= '9') {
            j++;
        }
        if (format[j] == '.') {
            j++;
            while (format[j] >= '0' && format[j] <= '9') {
                j++;
            }
        }
        char conversion = format[j];

        bool supported = conversion == 's' || conversion == 'd' || conversion == 'i' || conversion == 'c' || conversion == '%';
        // Cap the specification length so a huge width cannot make
        // snprintf do unbounded padding work; valid templates are short.
        if (!supported || j - i > 12 || (conversion != '%' && argIndex >= argsCount)) {
            dest[out++] = format[i];
            dest[out] = '\0';
            continue;
        }

        char spec[16];
        size_t specLength = j - i + 1;
        memcpy(spec, format + i, specLength);
        spec[specLength] = '\0';

        char piece[64];
        const char* piecePtr = piece;
        if (conversion == '%') {
            piece[0] = '%';
            piece[1] = '\0';
        } else if (conversion == 's') {
            const MessageArg& arg = args[argIndex++];
            if (arg.isString && specLength == 2) {
                // Plain %s: append the string directly so long names are
                // truncated by the destination bound, not by piece size.
                bounded_append(dest, destSize, arg.stringValue);
                out = strlen(dest);
                i = j;
                continue;
            }
            if (arg.isString) {
                snprintf(piece, sizeof(piece), spec, arg.stringValue);
            } else {
                snprintf(piece, sizeof(piece), "%d", arg.intValue);
            }
        } else if (conversion == 'c') {
            const MessageArg& arg = args[argIndex++];
            int value = arg.isString ? (unsigned char)arg.stringValue[0] : arg.intValue;
            snprintf(piece, sizeof(piece), spec, value);
        } else {
            const MessageArg& arg = args[argIndex++];
            if (arg.isString) {
                piecePtr = arg.stringValue;
            } else {
                snprintf(piece, sizeof(piece), spec, arg.intValue);
            }
        }

        bounded_append(dest, destSize, piecePtr);
        out = strlen(dest);
        i = j;
    }
    dest[out < destSize ? out : destSize - 1] = '\0';
}

template <size_t N>
inline void format_message(char* dest, size_t destSize, const char* format, const MessageArg (&args)[N])
{
    format_message(dest, destSize, format, args, N);
}

inline void format_message(char* dest, size_t destSize, const char* format)
{
    format_message(dest, destSize, format, NULL, 0);
}

} // namespace fallout

#endif /* FALLOUT_GAME_SAFE_TEXT_H_ */

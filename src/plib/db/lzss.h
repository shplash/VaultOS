#ifndef FALLOUT_PLIB_DB_LZSS_H_
#define FALLOUT_PLIB_DB_LZSS_H_

#include <stddef.h>
#include <stdio.h>

namespace fallout {

// Decodes exactly [length] compressed bytes from [in] into [dest], which has
// room for [capacity] bytes. Returns the number of bytes produced, or -1 if
// the input is truncated, the output would exceed [capacity], or an argument
// is invalid. Never reads past the claimed compressed length or writes past
// [capacity].
int lzss_decode_to_buf(FILE* in, unsigned char* dest, unsigned int length, size_t capacity);
void lzss_decode_to_file(FILE* in, FILE* out, unsigned int length);

} // namespace fallout

#endif /* FALLOUT_PLIB_DB_LZSS_H_ */

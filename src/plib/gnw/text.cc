#include "plib/gnw/text.h"

#include <stdio.h>
#include <string.h>

#include "platform_compat.h"
#include "plib/color/color.h"
#include "plib/db/db.h"
#include "plib/gnw/memory.h"

namespace fallout {

// The maximum number of text fonts.
#define TEXT_FONT_MAX 10

// The maximum number of font managers.
#define FONT_MANAGER_MAX 10

static int load_font(int n);
static void GNW_text_font(int font_num);
static bool text_font_exists(int font_num, FontMgrPtr* mgr);
static void GNW_text_to_buf(unsigned char* buf, const char* str, int swidth, int fullw, int color);
static int GNW_text_height();
static int GNW_text_width(const char* str);
static int GNW_text_char_width(char c);
static int GNW_text_mono_width(const char* str);
static int GNW_text_spacing();
static int GNW_text_size(const char* str);
static int GNW_text_max();

// 0x53A204
static int curr_font_num = -1;

// 0x53A208
static int total_managers = 0;

// 0x53A20C
text_to_buf_func* text_to_buf = NULL;

// 0x53A210
text_height_func* text_height = NULL;

// 0x53A214
text_width_func* text_width = NULL;

// 0x53A218
text_char_width_func* text_char_width = NULL;

// 0x53A21C
text_mono_width_func* text_mono_width = NULL;

// 0x53A220
text_spacing_func* text_spacing = NULL;

// 0x53A224
text_size_func* text_size = NULL;

// 0x53A228
text_max_func* text_max = NULL;

// 0x6ABE98
static Font font[TEXT_FONT_MAX];

// 0x6ABF60
static FontMgr font_managers[FONT_MANAGER_MAX];

// 0x6AC118
static Font* curr_font;

// 0x4C161C
int GNW_text_init()
{
    // 0x4C15F0
    static FontMgr GNW_font_mgr = {
        0,
        9,
        GNW_text_font,
        GNW_text_to_buf,
        GNW_text_height,
        GNW_text_width,
        GNW_text_char_width,
        GNW_text_mono_width,
        GNW_text_spacing,
        GNW_text_size,
        GNW_text_max,
    };

    int i;
    int first_font;

    first_font = -1;

    for (i = 0; i < TEXT_FONT_MAX; i++) {
        if (load_font(i) == -1) {
            font[i].num = 0;
        } else {
            if (first_font == -1) {
                first_font = i;
            }
        }
    }

    if (first_font == -1) {
        return -1;
    }

    if (text_add_manager(&GNW_font_mgr) == -1) {
        return -1;
    }

    text_font(first_font);

    return 0;
}


// 0x4C168C
void GNW_text_exit()
{
    for (int i = 0; i < TEXT_FONT_MAX; i++) {
        if (font[i].info != NULL) {
            mem_free(font[i].info);
            font[i].info = NULL;
        }
        if (font[i].data != NULL) {
            mem_free(font[i].data);
            font[i].data = NULL;
        }
        font[i].num = 0;
        font[i].height = 0;
        font[i].spacing = 0;
        font[i].dataSize = 0;
    }
    curr_font = NULL;
    curr_font_num = -1;
    total_managers = 0;
    text_to_buf = NULL;
    text_height = NULL;
    text_width = NULL;
    text_char_width = NULL;
    text_mono_width = NULL;
    text_spacing = NULL;
    text_size = NULL;
    text_max = NULL;
}


// 0x4C16BC
static int load_font(int n)
{
    if (n < 0 || n >= TEXT_FONT_MAX) return -1;

    char path[COMPAT_MAX_PATH];
    snprintf(path, sizeof(path), "font%d.fon", n);

    Font* textFontDescriptor = &(font[n]);
    if (textFontDescriptor->info != NULL) {
        mem_free(textFontDescriptor->info);
        textFontDescriptor->info = NULL;
    }
    if (textFontDescriptor->data != NULL) {
        mem_free(textFontDescriptor->data);
        textFontDescriptor->data = NULL;
    }
    textFontDescriptor->num = 0;
    textFontDescriptor->height = 0;
    textFontDescriptor->spacing = 0;
    textFontDescriptor->dataSize = 0;

    DB_FILE* stream = db_fopen(path, "rb");
    if (stream == NULL) return -1;

    int rc = -1;
    int num = 0;
    int height = 0;
    int spacing = 0;
    int glyphsPtr = 0;
    int dataPtr = 0;
    long fileLength = -1;
    long headerSize = 0;
    long long dataSize = 0;
    if (db_fread(&num, 4, 1, stream) != 1) goto out;
    if (db_fread(&height, 4, 1, stream) != 1) goto out;
    if (db_fread(&spacing, 4, 1, stream) != 1) goto out;
    if (db_fread(&glyphsPtr, 4, 1, stream) != 1) goto out;
    if (db_fread(&dataPtr, 4, 1, stream) != 1) goto out;

    // Validate every header field before allocating or indexing. Real
    // Fallout fonts have <=256 glyphs, small heights and non-negative
    // spacing; caps are generous multiples of that.
    if (num <= 0 || num > 256 || height <= 0 || height > 256
        || spacing < 0 || spacing > 64) {
        goto out;
    }

    textFontDescriptor->info = (FontInfo*)mem_malloc(sizeof(FontInfo) * (size_t)num);
    if (textFontDescriptor->info == NULL) goto out;
    if (db_fread(textFontDescriptor->info, sizeof(FontInfo), (size_t)num, stream) != (size_t)num) goto out;

    // Data size is the max over ALL glyphs (not just the last), computed
    // with overflow-checked arithmetic.
    for (int i = 0; i < num; i++) {
        int width = textFontDescriptor->info[i].width;
        int offset = textFontDescriptor->info[i].offset;
        if (width < 0 || width > 256 || offset < 0) goto out;
        long long glyphEnd = (long long)offset + (long long)height * ((width + 7) / 8);
        if (glyphEnd > dataSize) dataSize = glyphEnd;
    }
    if (dataSize <= 0 || dataSize > 1048576) goto out;

    fileLength = db_filelength(stream);
    headerSize = 20 + (long)sizeof(FontInfo) * num;
    if (fileLength >= 0 && dataSize > fileLength - headerSize) goto out;

    textFontDescriptor->data = (unsigned char*)mem_malloc((size_t)dataSize);
    if (textFontDescriptor->data == NULL) goto out;
    if (db_fread(textFontDescriptor->data, 1, (size_t)dataSize, stream) != (size_t)dataSize) goto out;

    textFontDescriptor->num = num;
    textFontDescriptor->height = height;
    textFontDescriptor->spacing = spacing;
    textFontDescriptor->dataSize = (int)dataSize;
    rc = 0;

out:
    if (rc != 0) {
        if (textFontDescriptor->data != NULL) {
            mem_free(textFontDescriptor->data);
            textFontDescriptor->data = NULL;
        }
        if (textFontDescriptor->info != NULL) {
            mem_free(textFontDescriptor->info);
            textFontDescriptor->info = NULL;
        }
        textFontDescriptor->num = 0;
        textFontDescriptor->dataSize = 0;
    }
    db_fclose(stream);
    return rc;
}


// 0x4C1840
int text_add_manager(FontMgrPtr mgr)
{
    if (mgr == NULL || total_managers >= FONT_MANAGER_MAX) return -1;
    if (mgr->low_font_num > mgr->high_font_num) return -1;
    if (mgr->text_font == NULL || mgr->text_to_buf == NULL || mgr->text_height == NULL
        || mgr->text_width == NULL || mgr->text_char_width == NULL
        || mgr->text_mono_width == NULL || mgr->text_spacing == NULL
        || mgr->text_size == NULL || mgr->text_max == NULL) {
        return -1;
    }
    for (int k = mgr->low_font_num; k <= mgr->high_font_num; k++) {
        FontMgrPtr existing;
        if (text_font_exists(k, &existing)) return -1;
        if (k == mgr->high_font_num) break;
    }
    memcpy(&(font_managers[total_managers]), mgr, sizeof(*mgr));
    total_managers++;
    return 0;
}


// 0x4C18B4
int text_remove_manager(int font_num)
{
    FontMgrPtr mgr;
    if (!text_font_exists(font_num, &mgr)) return -1;
    for (int k = 0; k < total_managers; k++) {
        if (&(font_managers[k]) == mgr) {
            if (curr_font_num >= font_managers[k].low_font_num
                && curr_font_num <= font_managers[k].high_font_num) {
                return -1;
            }
            if (k + 1 < total_managers) {
                memmove(&(font_managers[k]), &(font_managers[k + 1]),
                    sizeof(FontMgr) * (size_t)(total_managers - k - 1));
            }
            total_managers -= 1;
            return 0;
        }
    }
    return -1;
}


// 0x4C196C
static void GNW_text_font(int font_num)
{
    if (font_num < 0 || font_num >= TEXT_FONT_MAX) return;
    if (font[font_num].num == 0 || font[font_num].info == NULL || font[font_num].data == NULL) return;
    curr_font = &(font[font_num]);
}

int text_curr()
{
    return curr_font_num;
}


// 0x4C199C
void text_font(int font_num)
{
    FontMgrPtr mgr;
    if (!text_font_exists(font_num, &mgr)) return;
    // For the built-in GNW manager, refuse to switch to a font that failed
    // to load; keeping the previous font is safer than a stale/null one.
    if (mgr->text_font == GNW_text_font) {
        if (font_num < 0 || font_num >= TEXT_FONT_MAX || font[font_num].num == 0) return;
    }
    text_to_buf = mgr->text_to_buf;
    text_height = mgr->text_height;
    text_width = mgr->text_width;
    text_char_width = mgr->text_char_width;
    text_mono_width = mgr->text_mono_width;
    text_spacing = mgr->text_spacing;
    text_size = mgr->text_size;
    text_max = mgr->text_max;
    curr_font_num = font_num;
    mgr->text_font(font_num);
}

static bool text_font_exists(int font_num, FontMgrPtr* mgr)
{
    int k;
    if (mgr == NULL) return false;

    for (k = 0; k < total_managers; k++) {
        if (font_num >= font_managers[k].low_font_num && font_num <= font_managers[k].high_font_num) {
            *mgr = &(font_managers[k]);
            return true;
        }
    }

    return false;
}

// 0x4C1A70
// [buf] must hold at least curr_font->height rows of [fullw] bytes (plus one
// extra row when FONT_SHADOW is set - win_print reserves it). Glyph data
// was validated at load; destination writes are clipped to [swidth].
void GNW_text_to_buf(unsigned char* buf, const char* str, int swidth, int fullw, int color)
{
    if (buf == NULL || str == NULL || curr_font == NULL || curr_font->info == NULL
        || curr_font->data == NULL || swidth <= 0 || fullw <= 0) {
        return;
    }
    if (swidth > fullw) swidth = fullw;

    if ((color & FONT_SHADOW) != 0) {
        int shadowColor = color & ~FONT_SHADOW;
        if (swidth > 1) {
            GNW_text_to_buf(buf + fullw + 1, str, swidth - 1, fullw, colorTable[0]);
        }
        color = shadowColor;
    }

    int monospacedCharacterWidth = 0;
    if ((color & FONT_MONO) != 0) {
        monospacedCharacterWidth = GNW_text_max();
        if (monospacedCharacterWidth <= 0) return;
    }

    unsigned char* ptr = buf;
    while (*str != '\0') {
        unsigned char ch = (unsigned char)*str++;
        if (ch >= curr_font->num) continue;
        FontInfo* glyph = &(curr_font->info[ch]);
        if (glyph->width < 0 || glyph->offset < 0) continue;

        long long advance;
        long long startOffset = 0;
        if ((color & FONT_MONO) != 0) {
            advance = monospacedCharacterWidth;
            startOffset = (monospacedCharacterWidth - curr_font->spacing - glyph->width) / 2;
            if (startOffset < 0) startOffset = 0;
        } else {
            advance = (long long)glyph->width + curr_font->spacing;
        }
        if (advance < 0) continue;
        if ((ptr - buf) + advance > swidth) break;
        if ((ptr - buf) + startOffset + glyph->width > swidth) break;

        unsigned char* glyphPtr = ptr + startOffset;
        const unsigned char* glyphData = curr_font->data + glyph->offset;
        int glyphRowBytes = (glyph->width + 7) / 8;
        for (int y = 0; y < curr_font->height; y++) {
            const unsigned char* rowData = glyphData + (long long)y * glyphRowBytes;
            if (rowData + glyphRowBytes > curr_font->data + curr_font->dataSize) break;
            unsigned char* rowPtr = glyphPtr + (long long)y * fullw;
            for (int px = 0; px < glyph->width; px++) {
                if ((rowData[px / 8] & (0x80 >> (px % 8))) != 0) {
                    rowPtr[px] = (unsigned char)(color & 0xFF);
                }
            }
        }
        ptr += advance;
    }

    if ((color & FONT_UNDERLINE) != 0 && curr_font->height > 0) {
        long long length = ptr - buf;
        if (length > swidth) length = swidth;
        if (length > 0) {
            unsigned char* underlinePtr = buf + (long long)fullw * (curr_font->height - 1);
            for (long long pix = 0; pix < length; pix++) {
                underlinePtr[pix] = (unsigned char)(color & 0xFF);
            }
        }
    }
}

// 0x4C1C14
static int GNW_text_height()
{
    return curr_font != NULL ? curr_font->height : 0;
}

// 0x4C1C20
static int GNW_text_width(const char* str)
{
    if (str == NULL || curr_font == NULL || curr_font->info == NULL) return 0;
    long long len = 0;
    for (int i = 0; str[i] != '\0'; i++) {
        unsigned char ch = (unsigned char)str[i];
        if (ch < curr_font->num) {
            len += (long long)curr_font->spacing + curr_font->info[ch].width;
            if (len > 1000000000) return 1000000000;
        }
    }
    return len < 0 ? 0 : (int)len;
}

// 0x4C1C64
static int GNW_text_char_width(char c)
{
    if (curr_font == NULL || curr_font->info == NULL) return 0;
    unsigned char ch = (unsigned char)c;
    if (ch >= curr_font->num) return 0;
    int width = curr_font->info[ch].width;
    return width < 0 ? 0 : width;
}

// 0x4C1C78
static int GNW_text_mono_width(const char* str)
{
    if (str == NULL) return 0;
    long long width = (long long)GNW_text_max() * (long long)strlen(str);
    if (width > 1000000000) return 1000000000;
    return width < 0 ? 0 : (int)width;
}

// 0x4C1C98
static int GNW_text_spacing()
{
    return curr_font != NULL ? curr_font->spacing : 0;
}

// 0x4C1CA4
static int GNW_text_size(const char* str)
{
    long long size = (long long)GNW_text_width(str) * GNW_text_height();
    if (size > 1000000000) return 1000000000;
    return size < 0 ? 0 : (int)size;
}

// 0x4C1CB8
static int GNW_text_max()
{
    if (curr_font == NULL || curr_font->info == NULL) return 0;
    int len = 0;
    for (int i = 0; i < curr_font->num; i++) {
        if (len < curr_font->info[i].width) len = curr_font->info[i].width;
    }
    len += curr_font->spacing;
    return len < 0 ? 0 : len;
}

} // namespace fallout

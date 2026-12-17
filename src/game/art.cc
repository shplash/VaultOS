#include "game/art.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/anim.h"
#include "game/game.h"
#include "game/gconfig.h"
#include "game/object.h"
#include "game/proto.h"
#include "platform_compat.h"
#include "plib/gnw/debug.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/memory.h"

namespace fallout {

typedef struct ArtListDescription {
    int flags;
    char dir[16];
    char* fileNames; // dynamic array of null terminated strings 13 bytes long each
    int fileNamesLength; // number of entries in list
} ArtListDescription;

static int art_readSubFrameData(unsigned char* data, unsigned char* end, DB_FILE* stream, int count, int* paddingPtr, int* consumedPtr);
static bool art_validate_header(const Art* art);
static int art_readFrameData(Art* art, DB_FILE* stream);
static int art_writeSubFrameData(unsigned char* data, DB_FILE* stream, int count);
static int art_writeFrameData(Art* art, DB_FILE* stream);
static int artGetDataSize(Art* art);
static int paddingForSize(int size);

// 0x4FEAB4
static ArtListDescription art[OBJ_TYPE_COUNT] = {
    { 0, "items", NULL, 0 },
    { 0, "critters", NULL, 0 },
    { 0, "scenery", NULL, 0 },
    { 0, "walls", NULL, 0 },
    { 0, "tiles", NULL, 0 },
    { 0, "misc", NULL, 0 },
    { 0, "intrface", NULL, 0 },
    { 0, "inven", NULL, 0 },
    { 0, "heads", NULL, 0 },
    { 0, "backgrnd", NULL, 0 },
    { 0, "skilldex", NULL, 0 },
};

// 0x4FEBE8
static const char* head1 = "gggnnnbbbgnb";

// 0x4FEBEC
static const char* head2 = "vfngfbnfvppp";

// Current native look base fid.
//
// 0x4FEBF0
int art_vault_guy_num = 0;

// 4FEBF4
int art_vault_person_nums[GENDER_COUNT];

// Index of "grid001.frm" in tiles.lst.
//
// 0x4FEBFC
int art_mapper_blank_tile = 1;

// 0x56B700
Cache art_cache;

// 0x56B754
static char art_name[COMPAT_MAX_PATH];

// 0x56B858
HeadDescription* head_info;

// 0x56B85C
static int* anon_alias;

// 0x418170
int art_init()
{
    char path[COMPAT_MAX_PATH];
    DB_FILE* stream;
    char string[200];
    DB_DATABASE* old_db_handle;
    bool critter_db_selected;

    int cacheSize;
    if (!config_get_value(&game_config, GAME_CONFIG_SYSTEM_KEY, GAME_CONFIG_ART_CACHE_SIZE_KEY, &cacheSize)) {
        cacheSize = 8;
    }

    // Clamp config value so the shift cannot overflow (P3); 1..512 MiB.
    if (cacheSize < 1) cacheSize = 1;
    if (cacheSize > 512) cacheSize = 512;
    if (!cache_init(&art_cache, art_data_size, art_data_load, art_data_free, cacheSize << 20)) {
        debug_printf("cache_init failed in art_init\n");
        return -1;
    }

    for (int objectType = 0; objectType < OBJ_TYPE_COUNT; objectType++) {
        art[objectType].flags = 0;
        snprintf(path, sizeof(path), "%s%s%s\\%s.lst",
            cd_path_base,
            "art\\",
            art[objectType].dir,
            art[objectType].dir);

        if (objectType == OBJ_TYPE_CRITTER) {
            old_db_handle = db_current();
            critter_db_selected = true;
            db_select(critter_db_handle);
        }

        if (art_read_lst(path, &(art[objectType].fileNames), &(art[objectType].fileNamesLength)) != 0) {
            debug_printf("art_read_lst failed in art_init\n");
            if (critter_db_selected) {
                db_select(old_db_handle);
            }
            cache_exit(&art_cache);
            return -1;
        }

        if (objectType == OBJ_TYPE_CRITTER) {
            critter_db_selected = false;
            db_select(old_db_handle);
        }
    }

    anon_alias = (int*)mem_malloc(sizeof(*anon_alias) * (art[OBJ_TYPE_CRITTER].fileNamesLength > 0 ? art[OBJ_TYPE_CRITTER].fileNamesLength : 1));
    if (anon_alias != NULL && art[OBJ_TYPE_CRITTER].fileNamesLength > 0) {
        for (int i = 0; i < art[OBJ_TYPE_CRITTER].fileNamesLength; i++) anon_alias[i] = art_vault_guy_num;
    }
    if (anon_alias == NULL) {
        art[OBJ_TYPE_CRITTER].fileNamesLength = 0;
        debug_printf("Out of memory for anon_alias in art_init\n");
        cache_exit(&art_cache);
        return -1;
    }

    snprintf(path, sizeof(path), "%s%s%s\\%s.lst",
        cd_path_base,
        "art\\",
        art[OBJ_TYPE_CRITTER].dir,
        art[OBJ_TYPE_CRITTER].dir);

    old_db_handle = db_current();
    db_select(critter_db_handle);

    stream = db_fopen(path, "rt");
    if (stream == NULL) {
        debug_printf("Unable to open %s in art_init\n", path);
        db_select(old_db_handle);
        cache_exit(&art_cache);
        return -1;
    }

    char* critterFileNames = art[OBJ_TYPE_CRITTER].fileNames;
    for (int critterIndex = 0; critterIndex < art[OBJ_TYPE_CRITTER].fileNamesLength; critterIndex++) {
        if (compat_stricmp(critterFileNames, "hmjmps") == 0) {
            art_vault_person_nums[GENDER_MALE] = critterIndex;
        } else if (compat_stricmp(critterFileNames, "hfjmps") == 0) {
            art_vault_person_nums[GENDER_FEMALE] = critterIndex;
        }

        critterFileNames += 13;
    }

    for (int critterIndex = 0; critterIndex < art[OBJ_TYPE_CRITTER].fileNamesLength; critterIndex++) {
        if (!db_fgets(string, sizeof(string), stream)) {
            break;
        }

        char* sep1 = strchr(string, ',');
        if (sep1 != NULL) {
            anon_alias[critterIndex] = atoi(sep1 + 1);
        } else {
            anon_alias[critterIndex] = art_vault_guy_num;
        }
    }

    db_fclose(stream);
    db_select(old_db_handle);

    char* tileFileNames = art[OBJ_TYPE_TILE].fileNames;
    for (int tileIndex = 0; tileIndex < art[OBJ_TYPE_TILE].fileNamesLength; tileIndex++) {
        if (compat_stricmp(tileFileNames, "grid001.frm") == 0) {
            art_mapper_blank_tile = tileIndex;
        }
        tileFileNames += 13;
    }

    head_info = (HeadDescription*)mem_malloc(sizeof(*head_info) * (art[OBJ_TYPE_HEAD].fileNamesLength > 0 ? art[OBJ_TYPE_HEAD].fileNamesLength : 1));
    if (head_info != NULL && art[OBJ_TYPE_HEAD].fileNamesLength > 0) {
        memset(head_info, 0, sizeof(*head_info) * art[OBJ_TYPE_HEAD].fileNamesLength);
    }
    if (head_info == NULL) {
        art[OBJ_TYPE_HEAD].fileNamesLength = 0;
        debug_printf("Out of memory for head_info in art_init\n");
        cache_exit(&art_cache);
        return -1;
    }

    snprintf(path, sizeof(path), "%s%s%s\\%s.lst",
        cd_path_base,
        "art\\",
        art[OBJ_TYPE_HEAD].dir,
        art[OBJ_TYPE_HEAD].dir);

    stream = db_fopen(path, "rt");
    if (stream == NULL) {
        debug_printf("Unable to open %s in art_init\n", path);
        cache_exit(&art_cache);
        return -1;
    }

    for (int headIndex = 0; headIndex < art[OBJ_TYPE_HEAD].fileNamesLength; headIndex++) {
        char* sep1;
        char* sep2;
        char* sep3;
        char* sep4;

        if (!db_fgets(string, sizeof(string), stream)) {
            break;
        }

        sep1 = strchr(string, ',');
        if (sep1 != NULL) {
            *sep1 = '\0';
        } else {
            sep1 = string;
        }

        sep2 = strchr(sep1, ',');
        if (sep2 != NULL) {
            *sep2 = '\0';
        } else {
            sep2 = sep1;
        }

        head_info[headIndex].goodFidgetCount = atoi(sep1 + 1);

        sep3 = strchr(sep2, ',');
        if (sep3 != NULL) {
            *sep3 = '\0';
        } else {
            sep3 = sep2;
        }

        head_info[headIndex].neutralFidgetCount = atoi(sep2 + 1);

        sep4 = strpbrk(sep3 + 1, " ,;\t\n");
        if (sep4 != NULL) {
            *sep4 = '\0';
        }

        head_info[headIndex].badFidgetCount = atoi(sep3 + 1);
    }

    db_fclose(stream);

    return 0;
}

// 0x418684
void art_reset()
{
}

// 0x418688
void art_exit()
{
    cache_exit(&art_cache);

    mem_free(anon_alias);
    anon_alias = NULL;

    for (int index = 0; index < OBJ_TYPE_COUNT; index++) {
        mem_free(art[index].fileNames);
        art[index].fileNames = NULL;
    }

    mem_free(head_info);
    head_info = NULL;
}

// 0x4186C4
char* art_dir(int objectType)
{
    return objectType >= OBJ_TYPE_ITEM && objectType < OBJ_TYPE_COUNT ? art[objectType].dir : NULL;
}

// 0x4186E8
int art_get_disable(int objectType)
{
    return objectType >= OBJ_TYPE_ITEM && objectType < OBJ_TYPE_COUNT ? art[objectType].flags & 1 : 0;
}

// 0x41870C
void art_toggle_disable(int objectType)
{
    if (objectType >= 0 && objectType < OBJ_TYPE_COUNT) {
        art[objectType].flags ^= 1;
    }
}

// 0x418728
int art_total(int objectType)
{
    return objectType >= 0 && objectType < OBJ_TYPE_COUNT ? art[objectType].fileNamesLength : 0;
}

// 0x418748
int art_head_fidgets(int headFid)
{
    if (FID_TYPE(headFid) != OBJ_TYPE_HEAD) {
        return 0;
    }

    int head = headFid & 0xFFF;

    if (head_info == NULL || head < 0 || head >= art[OBJ_TYPE_HEAD].fileNamesLength) {
        return 0;
    }

    HeadDescription* headDescription = &(head_info[head]);

    int fidget = (headFid & 0xFF0000) >> 16;
    switch (fidget) {
    case FIDGET_GOOD:
        return headDescription->goodFidgetCount;
    case FIDGET_NEUTRAL:
        return headDescription->neutralFidgetCount;
    case FIDGET_BAD:
        return headDescription->badFidgetCount;
    }
    return 0;
}

// 0x4187C8
void scale_art(int fid, unsigned char* dest, int width, int height, int pitch)
{
    // NOTE: Original code is different. For unknown reason it directly calls
    // many art functions, for example instead of [art_ptr_lock] it calls lower level
    // [cache_lock], instead of [art_frame_width] is calls [frame_ptr], then get
    // width from frame's struct field. I don't know if this was intentional or
    // not. I've replaced these calls with higher level functions where
    // appropriate.

    CacheEntry* handle;
    Art* frm = art_ptr_lock(fid, &handle);
    if (frm == NULL) {
        return;
    }

    unsigned char* frameData = art_frame_data(frm, 0, 0);
    int frameWidth = art_frame_width(frm, 0, 0);
    int frameHeight = art_frame_length(frm, 0, 0);
    if (frameData == NULL || frameWidth <= 0 || frameHeight <= 0 || dest == NULL || width <= 0 || height <= 0 || pitch <= 0) {
        art_ptr_unlock(handle);
        return;
    }

    int remainingWidth = width - frameWidth;
    int remainingHeight = height - frameHeight;
    if (remainingWidth < 0 || remainingHeight < 0) {
        if (height * frameWidth >= width * frameHeight) {
            trans_cscale(frameData,
                frameWidth,
                frameHeight,
                frameWidth,
                dest + pitch * ((height - width * frameHeight / frameWidth) / 2),
                width,
                width * frameHeight / frameWidth,
                pitch);
        } else {
            trans_cscale(frameData,
                frameWidth,
                frameHeight,
                frameWidth,
                dest + (width - height * frameWidth / frameHeight) / 2,
                height * frameWidth / frameHeight,
                height,
                pitch);
        }
    } else {
        trans_buf_to_buf(frameData,
            frameWidth,
            frameHeight,
            frameWidth,
            dest + pitch * (remainingHeight / 2) + remainingWidth / 2,
            pitch);
    }

    art_ptr_unlock(handle);
}

// 0x41892C
Art* art_ptr_lock(int fid, CacheEntry** handlePtr)
{
    if (handlePtr == NULL) {
        return NULL;
    }

    Art* art = NULL;
    cache_lock(&art_cache, fid, (void**)&art, handlePtr);
    return art;
}

// 0x418954
unsigned char* art_ptr_lock_data(int fid, int frame, int direction, CacheEntry** handlePtr)
{
    Art* art;
    ArtFrame* frm;

    art = NULL;
    if (handlePtr) {
        cache_lock(&art_cache, fid, (void**)&art, handlePtr);
    }

    if (art != NULL) {
        frm = frame_ptr(art, frame, direction);
        if (frm != NULL) {

            return (unsigned char*)frm + sizeof(*frm);
        }
    }

    return NULL;
}

// 0x418998
unsigned char* art_lock(int fid, CacheEntry** handlePtr, int* widthPtr, int* heightPtr)
{
    if (handlePtr == NULL || widthPtr == NULL || heightPtr == NULL) {
        return NULL;
    }
    *handlePtr = NULL;

    Art* art = NULL;
    cache_lock(&art_cache, fid, (void**)&art, handlePtr);

    if (art == NULL) {
        return NULL;
    }

    // NOTE: Uninline.
    *widthPtr = art_frame_width(art, 0, 0);
    if (*widthPtr == -1) {
        return NULL;
    }

    // NOTE: Uninline.
    *heightPtr = art_frame_length(art, 0, 0);
    if (*heightPtr == -1) {
        return NULL;
    }

    // NOTE: Uninline.
    return art_frame_data(art, 0, 0);
}

// 0x418A2C
int art_ptr_unlock(CacheEntry* handle)
{
    return cache_unlock(&art_cache, handle);
}

// 0x418A48
int art_flush()
{
    return cache_flush(&art_cache);
}

// 0x418A60
int art_discard(int fid)
{
    if (cache_discard(&art_cache, fid) == 0) {
        return -1;
    }

    return 0;
}

// 0x418A7C
int art_get_base_name(int objectType, int id, char* dest)
{
    ArtListDescription* ptr;

    if (dest == NULL || objectType < OBJ_TYPE_ITEM || objectType >= OBJ_TYPE_COUNT) {
        return -1;
    }

    ptr = &(art[objectType]);

    if (ptr->fileNames == NULL || id < 0 || id >= ptr->fileNamesLength) {
        return -1;
    }

    // Entries are 13-byte NUL-terminated slots; dest is caller-sized >=13 in-tree.
    snprintf(dest, 13, "%s", ptr->fileNames + id * 13);

    return 0;
}

// 0x418AE8
int art_get_code(int animation, int weaponType, char* a3, char* a4)
{
    if (weaponType < 0 || weaponType >= WEAPON_ANIMATION_COUNT) {
        return -1;
    }

    if (animation >= ANIM_TAKE_OUT && animation <= ANIM_FIRE_CONTINUOUS) {
        *a4 = 'c' + (animation - ANIM_TAKE_OUT);
        if (weaponType == WEAPON_ANIMATION_NONE) {
            return -1;
        }

        *a3 = 'd' + (weaponType - 1);
        return 0;
    } else if (animation == ANIM_PRONE_TO_STANDING) {
        *a4 = 'h';
        *a3 = 'c';
        return 0;
    } else if (animation == ANIM_BACK_TO_STANDING) {
        *a4 = 'j';
        *a3 = 'c';
        return 0;
    } else if (animation == ANIM_CALLED_SHOT_PIC) {
        *a4 = 'a';
        *a3 = 'n';
        return 0;
    } else if (animation >= FIRST_SF_DEATH_ANIM) {
        *a4 = 'a' + (animation - FIRST_SF_DEATH_ANIM);
        *a3 = 'r';
        return 0;
    } else if (animation >= FIRST_KNOCKDOWN_AND_DEATH_ANIM) {
        *a4 = 'a' + (animation - FIRST_KNOCKDOWN_AND_DEATH_ANIM);
        *a3 = 'b';
        return 0;
    } else if (animation == ANIM_THROW_ANIM) {
        if (weaponType == WEAPON_ANIMATION_KNIFE) {
            // knife
            *a3 = 'd';
            *a4 = 'm';
        } else if (weaponType == WEAPON_ANIMATION_SPEAR) {
            // spear
            *a3 = 'g';
            *a4 = 'm';
        } else {
            // other -> probably rock or grenade
            *a3 = 'a';
            *a4 = 's';
        }
        return 0;
    } else if (animation == ANIM_DODGE_ANIM) {
        if (weaponType <= 0) {
            *a3 = 'a';
            *a4 = 'n';
        } else {
            *a3 = 'd' + (weaponType - 1);
            *a4 = 'e';
        }
        return 0;
    }

    *a4 = 'a' + animation;
    if (animation <= ANIM_WALK && weaponType > 0) {
        *a3 = 'd' + (weaponType - 1);
        return 0;
    }
    *a3 = 'a';

    return 0;
}

// 0x418BFC
char* art_get_name(int fid)
{
    int alias_fid;
    int index;
    int anim;
    int weapon_anim;
    int type;
    int v1;
    char code1;
    char code2;

    v1 = (fid & 0x70000000) >> 28;

    if (FID_TYPE(fid) < OBJ_TYPE_ITEM || FID_TYPE(fid) >= OBJ_TYPE_COUNT) {
        return NULL;
    }

    alias_fid = art_alias_fid(fid);
    if (alias_fid != -1) {
        fid = alias_fid;
    }

    *art_name = '\0';

    index = fid & 0xFFF;
    anim = FID_ANIM_TYPE(fid);
    weapon_anim = (fid & 0xF000) >> 12;
    type = FID_TYPE(fid);

    if (type < OBJ_TYPE_ITEM || type >= OBJ_TYPE_COUNT) {
        return NULL;
    }

    if (art[type].fileNames == NULL || index < 0 || index >= art[type].fileNamesLength) {
        return NULL;
    }

    if (type == OBJ_TYPE_HEAD && (anim < 0 || anim >= 12)) {
        return NULL;
    }

    switch (type) {
    case OBJ_TYPE_CRITTER:
        if (art_get_code(anim, weapon_anim, &code1, &code2) == -1) {
            return NULL;
        }

        if (v1) {
            snprintf(art_name, sizeof(art_name),
                "%s%s%s\\%s%c%c.fr%c",
                cd_path_base,
                "art\\",
                art[OBJ_TYPE_CRITTER].dir,
                art[OBJ_TYPE_CRITTER].fileNames + index * 13,
                code1,
                code2,
                v1 + 47);
        } else {
            snprintf(art_name, sizeof(art_name),
                "%s%s%s\\%s%c%c.frm",
                cd_path_base,
                "art\\",
                art[OBJ_TYPE_CRITTER].dir,
                art[OBJ_TYPE_CRITTER].fileNames + index * 13,
                code1,
                code2);
        }
        break;
    case OBJ_TYPE_HEAD:
        if (head2[anim] == 'f') {
            snprintf(art_name, sizeof(art_name),
                "%s%s%s\\%s%c%c%d.frm",
                cd_path_base,
                "art\\",
                art[OBJ_TYPE_HEAD].dir,
                art[OBJ_TYPE_HEAD].fileNames + index * 13,
                head1[anim],
                head2[anim],
                weapon_anim);
        } else {
            snprintf(art_name, sizeof(art_name),
                "%s%s%s\\%s%c%c.frm",
                cd_path_base,
                "art\\",
                art[OBJ_TYPE_HEAD].dir,
                art[OBJ_TYPE_HEAD].fileNames + index * 13,
                head1[anim],
                head2[anim]);
        }
        break;
    default:
        snprintf(art_name, sizeof(art_name),
            "%s%s%s\\%s",
            cd_path_base,
            "art\\",
            art[type].dir,
            art[type].fileNames + index * 13);
        break;
    }

    return art_name;
}

// 0x418E38
int art_read_lst(const char* path, char** artListPtr, int* artListSizePtr)
{
    DB_FILE* stream = db_fopen(path, "rt");
    if (stream == NULL) {
        return -1;
    }

    int count = 0;
    char string[200];
    while (db_fgets(string, sizeof(string), stream)) {
        count++;
    }

    db_fseek(stream, 0, SEEK_SET);

    if (count < 0 || count > 100000) {
        db_fclose(stream);
        return -1;
    }
    *artListSizePtr = count;
    *artListPtr = NULL;
    if (count == 0) {
        db_fclose(stream);
        return 0;
    }

    char* artList = (char*)mem_malloc(13 * (size_t)count);
    *artListPtr = artList;
    if (artList == NULL) {
        *artListSizePtr = 0;
        db_fclose(stream);
        return -1;
    }
    memset(artList, 0, 13 * (size_t)count);

    int written = 0;
    while (written < count && db_fgets(string, sizeof(string), stream)) {
        written++;
        char* brk = strpbrk(string, " ,;\r\t\n");
        if (brk != NULL) {
            *brk = '\0';
        }

        strncpy(artList, string, 12);
        artList[12] = '\0';

        artList += 13;
    }

    db_fclose(stream);

    return 0;
}

// 0x418F34
int art_frame_fps(Art* art)
{
    if (art == NULL) {
        return 10;
    }

    return art->framesPerSecond == 0 ? 10 : art->framesPerSecond;
}

// 0x418F4C
int art_frame_action_frame(Art* art)
{
    return art == NULL ? -1 : art->actionFrame;
}

// 0x418F60
int art_frame_max_frame(Art* art)
{
    return art == NULL ? -1 : art->frameCount;
}

// 0x418F74
int art_frame_width(Art* art, int frame, int direction)
{
    ArtFrame* frm;

    frm = frame_ptr(art, frame, direction);
    if (frm == NULL) {
        return -1;
    }

    return frm->width;
}

// 0x418F8C
int art_frame_length(Art* art, int frame, int direction)
{
    ArtFrame* frm;

    frm = frame_ptr(art, frame, direction);
    if (frm == NULL) {
        return -1;
    }

    return frm->height;
}

// 0x4197D4
int art_frame_width_length(Art* art, int frame, int direction, int* widthPtr, int* heightPtr)
{
    ArtFrame* frm;

    frm = frame_ptr(art, frame, direction);
    if (frm == NULL) {
        if (widthPtr != NULL) {
            *widthPtr = 0;
        }

        if (heightPtr != NULL) {
            *heightPtr = 0;
        }

        return -1;
    }

    if (widthPtr != NULL) {
        *widthPtr = frm->width;
    }

    if (heightPtr != NULL) {
        *heightPtr = frm->height;
    }

    return 0;
}

// 0x418FA8
int art_frame_hot(Art* art, int frame, int direction, int* xPtr, int* yPtr)
{
    ArtFrame* frm;

    frm = frame_ptr(art, frame, direction);
    if (frm == NULL) {
        return -1;
    }

    *xPtr = frm->x;
    *yPtr = frm->y;

    return 0;
}

// 0x418FD4
int art_frame_offset(Art* art, int rotation, int* xPtr, int* yPtr)
{
    if (art == NULL || xPtr == NULL || yPtr == NULL || rotation < 0 || rotation >= ROTATION_COUNT) {
        return -1;
    }

    *xPtr = art->xOffsets[rotation];
    *yPtr = art->yOffsets[rotation];

    return 0;
}

// 0x418FF8
unsigned char* art_frame_data(Art* art, int frame, int direction)
{
    ArtFrame* frm;

    frm = frame_ptr(art, frame, direction);
    if (frm == NULL) {
        return NULL;
    }

    return (unsigned char*)frm + sizeof(*frm);
}

// 0x419008
ArtFrame* frame_ptr(Art* art, int frame, int rotation)
{
    if (rotation < 0 || rotation >= 6) {
        return NULL;
    }

    if (art == NULL) {
        return NULL;
    }

    if (frame < 0 || frame >= art->frameCount) {
        return NULL;
    }

    if (!art_validate_header(art)) {
        return NULL;
    }
    // In-memory layout: header + dataSize file bytes + <=3 padding/frame/rotation.
    long long limit = (long long)sizeof(*art) + art->dataSize + 3LL * art->frameCount * ROTATION_COUNT + 3;
    long long offset = (long long)sizeof(*art) + art->dataOffsets[rotation] + art->padding[rotation];
    if (art->padding[rotation] < 0 || art->padding[rotation] > 3 * art->frameCount * ROTATION_COUNT + 3
        || offset < (long long)sizeof(*art) || offset + (long long)sizeof(ArtFrame) > limit) {
        return NULL;
    }
    for (int index = 0; index < frame; index++) {
        ArtFrame* cur = (ArtFrame*)((unsigned char*)art + offset);
        if (cur->width < 0 || cur->height < 0 || cur->size < 0
            || (long long)cur->size != (long long)cur->width * cur->height) {
            return NULL;
        }
        offset += (long long)sizeof(*cur) + cur->size + paddingForSize(cur->size);
        if (offset + (long long)sizeof(ArtFrame) > limit) {
            return NULL;
        }
    }
    ArtFrame* frm = (ArtFrame*)((unsigned char*)art + offset);
    if (frm->width < 0 || frm->height < 0 || frm->size < 0
        || (long long)frm->size != (long long)frm->width * frm->height
        || offset + (long long)sizeof(*frm) + frm->size > limit) {
        return NULL;
    }
    return frm;
}

// 0x419050
bool art_exists(int fid)
{
    bool result = false;
    DB_DATABASE* oldDb = INVALID_DATABASE_HANDLE;

    if (FID_TYPE(fid) == OBJ_TYPE_CRITTER) {
        oldDb = db_current();
        db_select(critter_db_handle);
    }

    char* filePath = art_get_name(fid);
    if (filePath != NULL) {
        dir_entry de;
        if (db_dir_entry(filePath, &de) != -1) {
            result = true;
        }
    }

    if (oldDb != INVALID_DATABASE_HANDLE) {
        db_select(oldDb);
    }

    return result;
}

// NOTE: Exactly the same implementation as `art_exists`.
//
// 0x4190B8
bool art_fid_valid(int fid)
{
    bool result = false;
    DB_DATABASE* oldDb = INVALID_DATABASE_HANDLE;

    if (FID_TYPE(fid) == OBJ_TYPE_CRITTER) {
        oldDb = db_current();
        db_select(critter_db_handle);
    }

    char* filePath = art_get_name(fid);
    if (filePath != NULL) {
        dir_entry de;
        if (db_dir_entry(filePath, &de) != -1) {
            result = true;
        }
    }

    if (oldDb != INVALID_DATABASE_HANDLE) {
        db_select(oldDb);
    }

    return result;
}

// 0x419120
int art_alias_num(int index)
{
    if (anon_alias == NULL || index < 0 || index >= art[OBJ_TYPE_CRITTER].fileNamesLength) {
        return art_vault_guy_num;
    }
    return anon_alias[index];
}

// 0x419134
int art_alias_fid(int fid)
{
    int type = FID_TYPE(fid);
    int anim = FID_ANIM_TYPE(fid);
    if (type == OBJ_TYPE_CRITTER) {
        if (anim == ANIM_ELECTRIFY
            || anim == ANIM_BURNED_TO_NOTHING
            || anim == ANIM_ELECTRIFIED_TO_NOTHING
            || anim == ANIM_ELECTRIFY_SF
            || anim == ANIM_BURNED_TO_NOTHING_SF
            || anim == ANIM_ELECTRIFIED_TO_NOTHING_SF
            || anim == ANIM_FIRE_DANCE
            || anim == ANIM_CALLED_SHOT_PIC) {
            // NOTE: Original code is slightly different. It uses many mutually
            // mirrored bitwise operators. Probably result of some macros for
            // getting/setting individual bits on fid.
            if (anon_alias == NULL || (fid & 0xFFF) >= art[OBJ_TYPE_CRITTER].fileNamesLength) {
                return -1;
            }
            return (fid & 0x70000000) | ((anim << 16) & 0xFF0000) | 0x1000000 | (fid & 0xF000) | (anon_alias[fid & 0xFFF] & 0xFFF);
        }
    }

    return -1;
}

// 0x4191D8
int art_data_size(int fid, int* sizePtr)
{
    DB_DATABASE* oldDb = INVALID_DATABASE_HANDLE;
    int result = -1;

    if (FID_TYPE(fid) == OBJ_TYPE_CRITTER) {
        oldDb = db_current();
        db_select(critter_db_handle);
    }

    char* artFilePath = art_get_name(fid);
    if (artFilePath != NULL) {
        DB_FILE* stream = NULL;

        stream = db_fopen(artFilePath, "rb");
        if (stream != NULL) {
            Art art;
            memset(&art, 0, sizeof(art));
            if (sizePtr != NULL && art_readFrameData(&art, stream) == 0) {
                int sz = artGetDataSize(&art);
                if (sz > 0) {
                    *sizePtr = sz;
                    result = 0;
                }
            }
            db_fclose(stream);
        }
    }

    if (oldDb != INVALID_DATABASE_HANDLE) {
        db_select(oldDb);
    }

    return result;
}

// 0x41924C
int art_data_load(int fid, int* sizePtr, unsigned char* data)
{
    DB_DATABASE* oldDb = INVALID_DATABASE_HANDLE;
    int result = -1;

    if (FID_TYPE(fid) == OBJ_TYPE_CRITTER) {
        oldDb = db_current();
        db_select(critter_db_handle);
    }

    char* artFileName = art_get_name(fid);
    if (artFileName != NULL) {
        if (data != NULL && sizePtr != NULL && load_frame_into(artFileName, data) == 0) {
            int sz = artGetDataSize((Art*)data);
            if (sz > 0) {
                *sizePtr = sz;
                result = 0;
            }
        }
    }

    if (oldDb != INVALID_DATABASE_HANDLE) {
        db_select(oldDb);
    }

    return result;
}

// 0x4192C0
void art_data_free(void* ptr)
{
    mem_free(ptr);
}

// 0x4192C8
int art_id(int objectType, int frmId, int animType, int a3, int rotation)
{
    int v7, v8, v9, v10;

    v10 = rotation;

    if (objectType != OBJ_TYPE_CRITTER) {
        goto zero;
    }

    if (animType == ANIM_FIRE_DANCE || animType < ANIM_FALL_BACK || animType > ANIM_FALL_FRONT_BLOOD) {
        goto zero;
    }

    v7 = ((a3 << 12) & 0xF000) | ((animType << 16) & 0xFF0000) | 0x1000000;
    v8 = ((rotation << 28) & 0x70000000) | v7;
    v9 = frmId & 0xFFF;

    if (art_exists(v9 | v8) != 0) {
        goto out;
    }

    if (objectType == rotation) {
        goto zero;
    }

    v10 = objectType;
    if (art_exists(v9 | v7 | 0x10000000) != 0) {
        goto out;
    }

zero:

    v10 = 0;

out:

    return ((v10 << 28) & 0x70000000) | (objectType << 24) | ((animType << 16) & 0xFF0000) | ((a3 << 12) & 0xF000) | (frmId & 0xFFF);
}

// Validate FRM header fields before they size allocations or offsets (C1).
// Valid FRMs: 1..4096 frames, dataSize covers every distinct rotation's
// frame records, offsets are monotonic and inside dataSize.
static bool art_validate_header(const Art* art)
{
    if (art == NULL) return false;
    if (art->frameCount < 1 || art->frameCount > 4096) return false;
    if (art->dataSize < 0 || art->dataSize > 64 * 1024 * 1024) return false;
    // Each distinct rotation needs at least frameCount record headers.
    int distinct = 0;
    for (int i = 0; i < ROTATION_COUNT; i++) {
        if (art->dataOffsets[i] < 0 || art->dataOffsets[i] > art->dataSize) return false;
        if (i > 0 && art->dataOffsets[i] < art->dataOffsets[i - 1]) return false;
        if (i == 0 || art->dataOffsets[i] != art->dataOffsets[i - 1]) distinct++;
    }
    if (art->dataOffsets[0] != 0) return false;
    long long minData = (long long)distinct * art->frameCount * 12; // file record header
    if ((long long)art->dataSize < minData) return false;
    return true;
}

// 0x4193A0
static int art_readSubFrameData(unsigned char* data, unsigned char* end, DB_FILE* stream, int count, int* paddingPtr, int* consumedPtr)
{
    unsigned char* ptr = data;
    int padding = 0;
    int consumed = 0;
    for (int index = 0; index < count; index++) {
        if (ptr == NULL || end == NULL || end - ptr < (long)sizeof(ArtFrame)) return -1;
        ArtFrame* frame = (ArtFrame*)ptr;

        if (db_freadInt16(stream, &(frame->width)) == -1) return -1;
        if (db_freadInt16(stream, &(frame->height)) == -1) return -1;
        if (db_freadInt32(stream, &(frame->size)) == -1) return -1;
        if (db_freadInt16(stream, &(frame->x)) == -1) return -1;
        if (db_freadInt16(stream, &(frame->y)) == -1) return -1;
        if (frame->width < 0 || frame->height < 0 || frame->size < 0
            || (long long)frame->size != (long long)frame->width * frame->height) return -1;
        if (end - ptr - (long)sizeof(ArtFrame) < frame->size) return -1;
        if (frame->size > 0 && db_fread(ptr + sizeof(ArtFrame), frame->size, 1, stream) != 1) return -1;

        consumed += 12 + frame->size;
        ptr += sizeof(ArtFrame) + frame->size;
        int pad = paddingForSize(frame->size);
        if (end - ptr < pad) return -1;
        memset(ptr, 0, pad);
        ptr += pad;
        padding += pad;
    }

    *paddingPtr = padding;
    *consumedPtr = consumed;
    return 0;
}

// 0x41945C
static int art_readFrameData(Art* art, DB_FILE* stream)
{
    if (art == NULL || stream == NULL) return -1;
    memset(art->padding, 0, sizeof(art->padding));
    if (db_freadInt32(stream, &(art->field_0)) == -1) return -1;
    if (db_freadInt16(stream, &(art->framesPerSecond)) == -1) return -1;
    if (db_freadInt16(stream, &(art->actionFrame)) == -1) return -1;
    if (db_freadInt16(stream, &(art->frameCount)) == -1) return -1;
    if (db_freadInt16List(stream, art->xOffsets, ROTATION_COUNT) == -1) return -1;
    if (db_freadInt16List(stream, art->yOffsets, ROTATION_COUNT) == -1) return -1;
    if (db_freadInt32List(stream, art->dataOffsets, ROTATION_COUNT) == -1) return -1;
    if (db_freadInt32(stream, &(art->dataSize)) == -1) return -1;
    if (!art_validate_header(art)) return -1;
    // The file must actually contain the claimed data (header is 62 bytes).
    long fileLength = db_filelength(stream);
    if (fileLength >= 0 && fileLength < 62L + art->dataSize) return -1;
    return 0;
}

// 0x419500
Art* load_frame(const char* path)
{
    if (path == NULL) return nullptr;
    DB_FILE* stream = db_fopen(path, "rb");
    if (stream == NULL) {
        return nullptr;
    }

    Art header;
    memset(&header, 0, sizeof(header));
    if (art_readFrameData(&header, stream) != 0) {
        db_fclose(stream);
        return nullptr;
    }
    db_fclose(stream);

    int size = artGetDataSize(&header);
    if (size <= 0) return nullptr;
    unsigned char* data = reinterpret_cast<unsigned char*>(mem_malloc(size));
    if (data == NULL) {
        return nullptr;
    }
    memset(data, 0, size);

    if (load_frame_into(path, data) != 0) {
        mem_free(data);
        return nullptr;
    }

    return reinterpret_cast<Art*>(data);
}

// 0x419600
int load_frame_into(const char* path, unsigned char* data)
{
    if (path == NULL || data == NULL) return -2;
    DB_FILE* stream = db_fopen(path, "rb");
    if (stream == NULL) {
        return -2;
    }

    Art* art = (Art*)data;
    if (art_readFrameData(art, stream) != 0) {
        db_fclose(stream);
        return -3;
    }

    int capacity = artGetDataSize(art);
    if (capacity <= 0) {
        db_fclose(stream);
        return -3;
    }
    unsigned char* end = data + capacity;

    int currentPadding = paddingForSize(sizeof(Art));
    int previousPadding = 0;
    int consumedTotal = 0;

    for (int index = 0; index < ROTATION_COUNT; index++) {
        art->padding[index] = currentPadding;

        if (index == 0 || art->dataOffsets[index - 1] != art->dataOffsets[index]) {
            // Offsets must match the sequential layout actually in the file.
            if (art->dataOffsets[index] != consumedTotal) {
                db_fclose(stream);
                return -4;
            }
            art->padding[index] += previousPadding;
            currentPadding += previousPadding;
            long long destOffset = (long long)sizeof(Art) + art->dataOffsets[index] + art->padding[index];
            if (destOffset < (long long)sizeof(Art) || destOffset >= capacity) {
                db_fclose(stream);
                return -4;
            }
            int consumed = 0;
            if (art_readSubFrameData(data + destOffset, end, stream, art->frameCount, &previousPadding, &consumed) != 0) {
                db_fclose(stream);
                return -5;
            }
            consumedTotal += consumed;
            if (consumedTotal > art->dataSize) {
                db_fclose(stream);
                return -5;
            }
        }
    }

    db_fclose(stream);
    if (consumedTotal != art->dataSize) return -6;
    return 0;
}

// 0x4196B0
static int art_writeSubFrameData(unsigned char* data, DB_FILE* stream, int count)
{
    unsigned char* ptr = data;
    for (int index = 0; index < count; index++) {
        ArtFrame* frame = (ArtFrame*)ptr;
        if (frame->width < 0 || frame->height < 0 || frame->size < 0
            || (long long)frame->size != (long long)frame->width * frame->height) return -1;

        if (db_fwriteInt16(stream, frame->width) == -1) return -1;
        if (db_fwriteInt16(stream, frame->height) == -1) return -1;
        if (db_fwriteInt32(stream, frame->size) == -1) return -1;
        if (db_fwriteInt16(stream, frame->x) == -1) return -1;
        if (db_fwriteInt16(stream, frame->y) == -1) return -1;
        if (frame->size > 0 && db_fwrite(ptr + sizeof(ArtFrame), frame->size, 1, stream) != 1) return -1;

        ptr += sizeof(ArtFrame) + frame->size;
        ptr += paddingForSize(frame->size);
    }

    return 0;
}

// 0x419778
static int art_writeFrameData(Art* art, DB_FILE* stream)
{
    if (db_fwriteInt32(stream, art->field_0) == -1) return -1;
    if (db_fwriteInt16(stream, art->framesPerSecond) == -1) return -1;
    if (db_fwriteInt16(stream, art->actionFrame) == -1) return -1;
    if (db_fwriteInt16(stream, art->frameCount) == -1) return -1;
    if (db_fwriteInt16List(stream, art->xOffsets, ROTATION_COUNT) == -1) return -1;
    if (db_fwriteInt16List(stream, art->yOffsets, ROTATION_COUNT) == -1) return -1;
    if (db_fwriteInt32List(stream, art->dataOffsets, ROTATION_COUNT) == -1) return -1;
    if (db_fwriteInt32(stream, art->dataSize) == -1) return -1;

    return 0;
}

// 0x419828
int save_frame(const char* path, unsigned char* data)
{
    if (data == NULL) {
        return -1;
    }

    DB_FILE* stream = db_fopen(path, "wb");
    if (stream == NULL) {
        return -1;
    }

    Art* art = (Art*)data;
    if (!art_validate_header(art)) {
        db_fclose(stream);
        return -1;
    }
    if (art_writeFrameData(art, stream) == -1) {
        db_fclose(stream);
        return -1;
    }

    for (int index = 0; index < ROTATION_COUNT; index++) {
        if (index == 0 || art->dataOffsets[index - 1] != art->dataOffsets[index]) {
            if (art_writeSubFrameData(data + sizeof(Art) + art->dataOffsets[index], stream, art->frameCount) != 0) {
                db_fclose(stream);
                return -1;
            }
        }
    }

    db_fclose(stream);
    return 0;
}

static int artGetDataSize(Art* art)
{
    if (!art_validate_header(art)) return -1;
    long long dataSize = (long long)sizeof(*art) + art->dataSize;
    for (int index = 0; index < ROTATION_COUNT; index++) {
        if (index == 0 || art->dataOffsets[index - 1] != art->dataOffsets[index]) {
            dataSize += 3LL * art->frameCount;
        }
    }
    dataSize += 3; // header padding
    if (dataSize <= 0 || dataSize > 128LL * 1024 * 1024) return -1;
    return (int)dataSize;
}

static int paddingForSize(int size)
{
    if (size < 0) return 0;
    return (sizeof(int) - size % sizeof(int)) % sizeof(int);
}

} // namespace fallout

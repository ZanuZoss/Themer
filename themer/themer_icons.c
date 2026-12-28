/* App icon preview, selection, live cache replacement and saved icon state.
 * This module is separate from the established wallpaper picker/renderer */

#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_silver_res.h"
#include "hb_sysfx.h"
#include "lvgl/lvgl.h"
#undef LV_USE_LODEPNG
#define LV_USE_LODEPNG 1
#define LODEPNG_NO_COMPILE_ALLOCATORS
#include "../build-support/lvgl/src/libs/lodepng/lodepng.h"
#include "themer_assets.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern void lodepng_free(void *ptr);
extern const lv_font_t lv_font_montserrat_12;

typedef struct {
    unsigned color_type, bitdepth, palette_count, key_defined;
    unsigned key_r, key_g, key_b;
    unsigned char palette[1024];
} themer_png_mode_t;
extern unsigned themer_lodepng_decode_raw(const unsigned char *input,
                                           size_t input_size,
                                           unsigned char **pixels,
                                           unsigned *width,
                                           unsigned *height,
                                           themer_png_mode_t *mode);
extern void themer_lodepng_raw_pixel(const unsigned char *pixels, size_t index,
                                     const themer_png_mode_t *mode,
                                     unsigned char rgba[4]);

#define ICON_DIR          "/Data/Themer/Icons"
#define ICON_STATE_DIR    "/Data/Themer/Settings/Icons"
#define HOME_STATE_FILE   "/iPod_Control/Device/IconState.plist"
#define APP_DIR           "/Apps"
#define THEMER_ICON_FILE  "/Apps/Themer.nanoapp/icon.bin"
#define BMC_THIS          0x089a78d0u
#define BMC_ENTRY_WORDS   6u
#define BMC_PINNED_REF    0x00010000u
#define ICON_BYTES        (32u + 112u * 112u * 4u)
#define ICON_ALLOC_BYTES  (ICON_BYTES + 24u)
#define ICON_SAVED_MAGIC  0x31434954u /* TIC1 */
#define ICON_COUNT_MAX    64
#define ICON_PAGE_SIZE    6
#define ICON_THUMB_SIZE   100
#define PICKER_THUMB_SIZE 32u
#define PICKER_THUMB_SLOTS 7u
#define PICKER_ITEMS_MAX  64
#define PICKER_NAME_SIZE  96
#define ICON_PATH_SIZE    288
#define SCREEN_W          240u
#define SCREEN_H          432u
#define WALLPAPER_FILE    "/Data/Themer/applied.bmh"
#define BMH_WP_BYTES      (32u + 4u + 252u * 4u + 240u * 432u)
#define WP_COLOR_BASE_ID   0x0dad02a7u
#define WP_STRIPES_BASE_ID 0x0dad02c1u
#define WP_DOTS_BASE_ID    0x0dad02dbu
#define WP_RIPPLES_BASE_ID 0x0dad02f5u
#define WP_2012_BLACK_ID   0x0dad030fu
#define WP_2012_GRAY_ID    0x0dad0310u

typedef struct {
    char name[64];
    char sbid[24];
    char folder[64];
    uint32_t id;
    bool native;
    uint8_t stage; /* 0 unchanged, 1 use selected PNG, 2 reset */
    char stage_path[ICON_PATH_SIZE];
} icon_item_t;

static icon_item_t s_items[ICON_COUNT_MAX];
static icon_item_t s_candidates[ICON_COUNT_MAX];
static int s_item_count;
static int s_page;
static int s_transition_direction;
static uint16_t s_thumb[ICON_PAGE_SIZE][ICON_THUMB_SIZE * ICON_THUMB_SIZE]
    __attribute__((aligned(4)));
static lv_image_dsc_t s_thumb_dsc[ICON_PAGE_SIZE];
/* The wallpaper screen and icon screen are mutually exclusive. Reuse the
 * wallpaper renderer's large buffers to keep the launch image within the
 * nano's available app heap */
extern uint8_t s_pixels[];
extern uint8_t s_source_pixels[];
#define s_background s_pixels
#define s_bmh_scratch s_source_pixels
static lv_image_dsc_t s_background_dsc;
static uint8_t s_small_wallpaper[ICON_THUMB_SIZE * ICON_THUMB_SIZE * 4u]
    __attribute__((aligned(4)));
static lv_obj_t *s_screen;
static lv_obj_t *s_gesture_screen;
static lv_obj_t *s_message;
static lv_obj_t *s_apply_button;
static void (*s_return_home)(void);
static bool s_batch_picker;
static int s_picker_item;
static char s_picker_folder[128];
static char s_picker_names[PICKER_ITEMS_MAX][PICKER_NAME_SIZE];
static bool s_picker_is_folder[PICKER_ITEMS_MAX];
static int s_picker_count;
static lv_image_dsc_t s_picker_thumb_dsc[PICKER_THUMB_SLOTS];
static int s_picker_thumb_first = -1;
static char s_notice[96];

static bool existing_buffer(volatile uint32_t *entry, uint32_t id, uint8_t **out);
static void scan_picker(void);

static const struct { const char *sbid; uint32_t id; const char *name; } s_native_order[] = {
    {"SBMusic",       0x0dad029au, "Music"},
    {"SBVideos",      0x0dad02a3u, "Videos"},
    {"SBFitness",     0x0dad029eu, "Fitness"},
    {"SBPodcasts",    0x0dad029bu, "Podcasts"},
    {"SBPhotos",      0x0dad029cu, "Photos"},
    {"SBRadio",       0x0dad02a0u, "Radio"},
    {"SBClocks",      0x0dad02a1u, "Clock"},
    {"SBSettings",    0x0dad029du, "Settings"},
    {"SBAudiobooks",  0x0dad0299u, "Audiobooks"},
    {"SBITunesU",     0x0dad02a2u, "iTunes U"},
    {"SBVoiceMemos",  0x0dad029fu, "Voice Memos"},
};

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t n)
{
    p[0] = (uint8_t)n; p[1] = (uint8_t)(n >> 8);
    p[2] = (uint8_t)(n >> 16); p[3] = (uint8_t)(n >> 24);
}

static lv_color_t col(uint32_t rgb) { return lv_color_hex(rgb); }

static lv_obj_t *text(lv_obj_t *parent, const char *value, uint32_t rgb,
                      const lv_font_t *font)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, value);
    lv_obj_set_style_text_color(label, col(rgb), 0);
    lv_obj_set_style_text_font(label, font, 0);
    return label;
}

static void button_style(lv_obj_t *button, bool primary)
{
    lv_obj_set_style_radius(button, 9, 0);
    lv_obj_set_style_bg_color(button, col(primary ? 0x007aff : 0xffffff), 0);
    lv_obj_set_style_bg_color(button, col(primary ? 0x0062cc : 0xe5e5ea), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(button, primary ? 0 : 1, 0);
    lv_obj_set_style_border_color(button, col(0xd1d1d6), 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
}

static bool ends_png(const char *name)
{
    size_t n = strlen(name);
    return n >= 4u &&
        (name[n - 4] == '.' &&
         (name[n - 3] == 'p' || name[n - 3] == 'P') &&
         (name[n - 2] == 'n' || name[n - 2] == 'N') &&
         (name[n - 1] == 'g' || name[n - 1] == 'G'));
}

static char fold_ascii(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static int name_compare(const char *a, const char *b)
{
    while (*a && *b) {
        char x = fold_ascii(*a++), y = fold_ascii(*b++);
        if (x != y) return (unsigned char)x - (unsigned char)y;
    }
    if (*a) return 1;
    if (*b) return -1;
    return 0;
}

static bool name_equal(const char *a, const char *b)
{
    while (*a && *b) if (fold_ascii(*a++) != fold_ascii(*b++)) return false;
    return *a == *b;
}

static bool is_ios_folder(const char *name)
{
    static const char want[] = "iOS.nanoapp";
    for (uint32_t i = 0; i < sizeof(want); ++i)
        if (fold_ascii(name[i]) != fold_ascii(want[i])) return false;
    return true;
}

static volatile uint32_t *cache_entry(uint32_t id)
{
    volatile uint32_t *head = (volatile uint32_t *)BMC_THIS;
    uint32_t first = head[0], count = head[1], table = head[2];
    if (!table || table < 0x08000000u || table >= 0x0c000000u ||
        id < first || id - first >= count || count > 100000u) return 0;
    return (volatile uint32_t *)(uintptr_t)table + (id - first) * BMC_ENTRY_WORDS;
}

static const themer_icon_asset_t *native_icon(uint32_t id)
{
    for (uint32_t i = 0; i < themer_native_icon_count; ++i)
        if (themer_native_icons[i].id == id) return &themer_native_icons[i];
    return 0;
}

static const themer_png_asset_t *wallpaper_png(uint32_t id)
{
    for (uint32_t i = 0; i < themer_default_wallpaper_count; ++i)
        if (themer_default_wallpapers[i].id == id) return &themer_default_wallpapers[i];
    return 0;
}

static void state_path(const icon_item_t *item, char path[ICON_PATH_SIZE])
{
    if (item->native) {
        lv_snprintf(path, ICON_PATH_SIZE, ICON_STATE_DIR "/N%08x.bmh", (unsigned)item->id);
    } else {
        lv_snprintf(path, ICON_PATH_SIZE, ICON_STATE_DIR "/A-%s.bmh", item->sbid);
    }
}

static bool stock_icon_available(uint32_t id)
{
    volatile uint32_t *entry = cache_entry(id);
    uint8_t *override = 0;
    return entry && entry[2] == ICON_BYTES &&
           (entry[1] != 0u || existing_buffer(entry, id, &override));
}

static bool parse_manifest(const char *folder, char *display, uint32_t display_cap,
                           char *sbid, uint32_t sbid_cap)
{
    char path[160];
    lv_snprintf(path, sizeof(path), APP_DIR "/%s/manifest.napp", folder);
    uint32_t size = hb_fs_size(path);
    if (size < 36u + 52u || size > 65536u) return false;
    uint8_t *buf = hb_os_alloc(size);
    if (!buf) return false;
    bool ok = hb_fs_read_chunked(path, buf, size) == size &&
        rd32(buf) == 0x504e4248u && rd32(buf + 4) == 1u &&
        rd32(buf + 5u * 4u) == size - 36u;
    if (ok) {
        const uint8_t *b = buf + 36u;
        uint32_t bundle_n = rd32(b + 44u);
        uint32_t sbid_off = rd32(b + 36u), name_off = rd32(b + 40u);
        if (rd32(b) != 0x50414248u || bundle_n != size - 36u ||
            sbid_off >= bundle_n || name_off >= bundle_n) ok = false;
        else {
            const char *sid = (const char *)b + sbid_off;
            const char *nam = (const char *)b + name_off;
            uint32_t i = 0;
            while (i + 1u < sbid_cap && sid[i] && (unsigned char)sid[i] >= 32u &&
                   (unsigned char)sid[i] < 127u && sid[i] != '/' && sid[i] != '\\') {
                sbid[i] = sid[i]; ++i;
            }
            sbid[i] = '\0';
            i = 0;
            while (i + 1u < display_cap && nam[i] && (unsigned char)nam[i] >= 32u &&
                   (unsigned char)nam[i] < 127u && nam[i] != '/' && nam[i] != '\\') {
                display[i] = nam[i]; ++i;
            }
            display[i] = '\0';
            if (!i || !sbid[0]) ok = false;
        }
    }
    hb_os_free(buf);
    return ok;
}

static bool folder_before(const char *a, const char *b)
{
    bool ai = is_ios_folder(a), bi = is_ios_folder(b);
    if (ai != bi) return ai;
    return strcmp(a, b) < 0;
}

static void sort_folders(char folders[ICON_COUNT_MAX][64], int count)
{
    for (int i = 1; i < count; ++i) {
        char temp[64];
        memcpy(temp, folders[i], sizeof(temp));
        int j = i;
        while (j > 0 && folder_before(temp, folders[j - 1])) {
            memcpy(folders[j], folders[j - 1], 64u); --j;
        }
        memcpy(folders[j], temp, 64u);
    }
}

static int home_ids(char ids[ICON_COUNT_MAX][32])
{
    uint32_t size = hb_fs_size(HOME_STATE_FILE);
    if (size < 64u || size > 65536u) return 0;
    char *xml = hb_os_alloc(size + 1u);
    if (!xml) return 0;
    if (hb_fs_read_chunked(HOME_STATE_FILE, xml, size) != size) {
        hb_os_free(xml); return 0;
    }
    xml[size] = '\0';
    const char *key = "<key>sbIconList</key>";
    char *p = xml;
    size_t key_len = strlen(key);
    while (*p) {
        if (strncmp(p, key, key_len) == 0) break;
        ++p;
    }
    if (!*p) { hb_os_free(xml); return 0; }
    p += strlen(key);
    while (*p && strncmp(p, "<array>", 7u) != 0) ++p;
    if (!*p) { hb_os_free(xml); return 0; }
    p += 7u;
    int depth = 1, count = 0;
    while (*p && depth && count < ICON_COUNT_MAX) {
        if (strncmp(p, "<array>", 7u) == 0) { ++depth; p += 7u; continue; }
        if (strncmp(p, "</array>", 8u) == 0) { --depth; p += 8u; continue; }
        if (depth >= 2 && strncmp(p, "<string>", 8u) == 0) {
            p += 8u;
            size_t n = 0;
            while (p[n] && strncmp(p + n, "</string>", 9u) != 0 && n < 31u) ++n;
            if (n && n < 32u && strncmp(p + n, "</string>", 9u) == 0) {
                memcpy(ids[count], p, n); ids[count][n] = '\0'; ++count;
                p += n + 9u;
            }
            continue;
        }
        ++p;
    }
    hb_os_free(xml);
    return count;
}

static void scan_apps(void)
{
    s_item_count = 0;
    memset(s_candidates, 0, sizeof(s_candidates));
    char home[ICON_COUNT_MAX][32];
    int home_count = home_ids(home);
    if (!home_count) return;

    char folders[ICON_COUNT_MAX][64];
    int folder_count = 0;
    hb_dir_t dir;
    bool is_dir = false;
    char name[96];
    if (hb_fs_dir_open(&dir, APP_DIR, false)) {
        while (folder_count < ICON_COUNT_MAX &&
               hb_fs_dir_next(&dir, name, sizeof(name), &is_dir)) {
            size_t n = strlen(name);
            if (!is_dir || n < 9u || n >= 64u || name[0] == '.' ||
                !name_equal(name + n - 8u, ".nanoapp")) continue;
            lv_strlcpy(folders[folder_count++], name, sizeof(folders[0]));
        }
        hb_fs_dir_close(&dir);
    }
    sort_folders(folders, folder_count);

    volatile uint32_t *head = (volatile uint32_t *)BMC_THIS;
    uint32_t cache_first = head[0], cache_count = head[1];
    /* The resident reserves 64 lazy icon entries before registering apps */
    uint32_t icon_first = cache_count >= 64u ? cache_first + cache_count - 64u : 0u;
    int candidate_count = 0, app_index = 0;
    for (int i = 0; i < folder_count && candidate_count < ICON_COUNT_MAX; ++i) {
        icon_item_t candidate;
        memset(&candidate, 0, sizeof(candidate));
        if (!parse_manifest(folders[i], candidate.name, sizeof(candidate.name),
                            candidate.sbid, sizeof(candidate.sbid))) continue;
        size_t folder_len = strlen(folders[i]);
        if (folder_len <= 8u || folder_len - 8u >= sizeof(candidate.name)) continue;
        memcpy(candidate.name, folders[i], folder_len - 8u);
        candidate.name[folder_len - 8u] = '\0';
        uint32_t id = icon_first ? icon_first + (uint32_t)app_index : 0u;
        ++app_index;
        if (!id || !cache_entry(id)) continue;
        lv_strlcpy(candidate.folder, folders[i], sizeof(candidate.folder));
        candidate.id = id;
        candidate.native = false;
        s_candidates[candidate_count++] = candidate;
    }

    for (int h = 0; h < home_count && s_item_count < ICON_COUNT_MAX; ++h) {
        bool added = false;
        for (uint32_t n = 0; n < sizeof(s_native_order) / sizeof(s_native_order[0]); ++n) {
            if (strcmp(home[h], s_native_order[n].sbid) != 0 ||
                !stock_icon_available(s_native_order[n].id)) continue;
            icon_item_t *item = &s_items[s_item_count++];
            memset(item, 0, sizeof(*item));
            item->id = s_native_order[n].id; item->native = true;
            lv_strlcpy(item->sbid, s_native_order[n].sbid, sizeof(item->sbid));
            lv_strlcpy(item->name, s_native_order[n].name, sizeof(item->name));
            added = true; break;
        }
        if (added) continue;
        for (int c = 0; c < candidate_count; ++c) {
            if (strcmp(home[h], s_candidates[c].sbid) != 0) continue;
            s_items[s_item_count++] = s_candidates[c]; break;
        }
    }
}

static bool decode_png(const uint8_t *png, uint32_t size, uint8_t *rgba,
                       uint32_t width_out, uint32_t height_out)
{
    if (!png || size < 33u || memcmp(png, "\x89PNG\r\n\x1a\n", 8u) != 0) return false;
    uint32_t w = ((uint32_t)png[16] << 24) | ((uint32_t)png[17] << 16) |
                 ((uint32_t)png[18] << 8) | png[19];
    uint32_t h = ((uint32_t)png[20] << 24) | ((uint32_t)png[21] << 16) |
                 ((uint32_t)png[22] << 8) | png[23];
    if (!w || !h || w > 2048u || h > 2048u || (uint64_t)w * h > 1048576u) return false;
    unsigned out_w = 0, out_h = 0;
    unsigned char *decoded = 0;
    themer_png_mode_t mode;
    unsigned error = themer_lodepng_decode_raw(png, size, &decoded, &out_w,
                                                &out_h, &mode);
    if (error || !decoded || out_w != w || out_h != h) {
        if (decoded) lodepng_free(decoded);
        return false;
    }
    memset(rgba, 0, width_out * height_out * 4u);
    uint32_t fit_w = width_out, fit_h = height_out;
    if ((uint64_t)w * height_out > (uint64_t)h * width_out)
        fit_h = (uint32_t)((uint64_t)h * width_out / w);
    else
        fit_w = (uint32_t)((uint64_t)w * height_out / h);
    if (!fit_w) fit_w = 1u;
    if (!fit_h) fit_h = 1u;
    uint32_t xoff = (width_out - fit_w) / 2u, yoff = (height_out - fit_h) / 2u;
    const uint8_t *src = (const uint8_t *)decoded;
    for (uint32_t y = 0; y < fit_h; ++y) {
        uint32_t sy = (uint32_t)(((uint64_t)y * h) / fit_h);
        for (uint32_t x = 0; x < fit_w; ++x) {
            uint32_t sx = (uint32_t)(((uint64_t)x * w) / fit_w);
            uint8_t pixel[4];
            themer_lodepng_raw_pixel(src, (size_t)sy * w + sx, &mode, pixel);
            uint8_t *d = rgba + ((size_t)(y + yoff) * width_out + x + xoff) * 4u;
            d[0] = pixel[2]; d[1] = pixel[1]; d[2] = pixel[0]; d[3] = pixel[3];
        }
    }
    lodepng_free(decoded);
    return true;
}

static bool load_png_path(const char *path, uint8_t *rgba,
                          uint32_t width, uint32_t height)
{
    uint32_t n = hb_fs_size(path);
    if (n < 33u || n > 8u * 1024u * 1024u) return false;
    uint8_t *file = hb_os_alloc(n);
    if (!file) return false;
    bool ok = hb_fs_read_chunked(path, file, n) == n &&
              decode_png(file, n, rgba, width, height);
    hb_os_free(file);
    return ok;
}

static bool load_bmh(const char *path, uint8_t *bmh)
{
    return hb_fs_size(path) == ICON_BYTES &&
           hb_fs_read(path, bmh, ICON_BYTES) == ICON_BYTES &&
           rd16(bmh) == 0x1888u && rd32(bmh + 16u) == 112u &&
           rd32(bmh + 20u) == 112u && rd32(bmh + 28u) == ICON_BYTES - 32u;
}

static bool saved_icon_path(const icon_item_t *item, char path[ICON_PATH_SIZE])
{
    state_path(item, path);
    return hb_fs_size(path) == ICON_BYTES;
}

static void raw_bmh_to_thumb(const uint8_t *bmh, uint8_t *out)
{
    const uint8_t *src = bmh + 32u;
    for (uint32_t y = 0; y < ICON_THUMB_SIZE; ++y) {
        uint32_t sy = y * 112u / ICON_THUMB_SIZE;
        for (uint32_t x = 0; x < ICON_THUMB_SIZE; ++x) {
            uint32_t sx = x * 112u / ICON_THUMB_SIZE;
            const uint8_t *p = src + (sy * 112u + sx) * 4u;
            uint8_t *d = out + (y * ICON_THUMB_SIZE + x) * 4u;
            d[0] = p[0]; d[1] = p[1]; d[2] = p[2]; d[3] = p[3];
        }
    }
}

static bool item_default_thumb(int index, uint8_t *out)
{
    icon_item_t *item = &s_items[index];
    if (item->native) {
        const themer_icon_asset_t *icon = native_icon(item->id);
        if (!icon || icon->size != ICON_THUMB_SIZE * ICON_THUMB_SIZE * 3u) return false;
        for (uint32_t i = 0; i < ICON_THUMB_SIZE * ICON_THUMB_SIZE; ++i) {
            const uint8_t *src = icon->rgb565a + i * 3u;
            uint16_t rgb = rd16(src);
            uint8_t *dst = out + i * 4u;
            dst[0] = (uint8_t)(((rgb & 31u) * 255u + 15u) / 31u);
            dst[1] = (uint8_t)((((rgb >> 5u) & 63u) * 255u + 31u) / 63u);
            dst[2] = (uint8_t)((((rgb >> 11u) & 31u) * 255u + 15u) / 31u);
            dst[3] = src[2];
        }
        return true;
    }
    char path[160];
    lv_snprintf(path, sizeof(path), APP_DIR "/%s/icon.bin", item->folder);
    if (!load_bmh(path, s_bmh_scratch)) return false;
    raw_bmh_to_thumb(s_bmh_scratch, out);
    return true;
}

static bool item_thumb(int index, uint8_t *out)
{
    icon_item_t *item = &s_items[index];
    if (item->stage == 2u) return item_default_thumb(index, out);
    if (item->stage == 1u) return load_png_path(item->stage_path, out,
                                               ICON_THUMB_SIZE, ICON_THUMB_SIZE);
    char path[ICON_PATH_SIZE];
    if (saved_icon_path(item, path)) {
        if (load_bmh(path, s_bmh_scratch)) { raw_bmh_to_thumb(s_bmh_scratch, out); return true; }
    }
    return item_default_thumb(index, out);
}

/* Use the same RGB565 format as Themer's working wallpaper thumbnails. The
 * app icons have transparent corners, so composite them onto the wallpaper
 * before packing to RGB565. This avoids the ARGB image path that rendered as
 * empty circles on the nano */
static bool render_icon_thumb(int index, int local, uint16_t *out)
{
    uint8_t *rgba = s_small_wallpaper;
    if (!item_thumb(index, rgba)) return false;
    int tile_x = 2 + (local % 2) * 120;
    int tile_y = 36 + (local / 2) * 116;
    int image_x = tile_x + (116 - ICON_THUMB_SIZE) / 2;
    int image_y = tile_y;
    for (uint32_t y = 0; y < ICON_THUMB_SIZE; ++y) {
        for (uint32_t x = 0; x < ICON_THUMB_SIZE; ++x) {
            const uint8_t *src = rgba + (y * ICON_THUMB_SIZE + x) * 4u;
            const uint8_t *bg = s_background +
                ((uint32_t)(image_y + (int)y) * SCREEN_W +
                 (uint32_t)(image_x + (int)x)) * 4u;
            uint32_t alpha = src[3], inverse = 255u - alpha;
            uint32_t blue = (src[0] * alpha + bg[0] * inverse + 127u) / 255u;
            uint32_t green = (src[1] * alpha + bg[1] * inverse + 127u) / 255u;
            uint32_t red = (src[2] * alpha + bg[2] * inverse + 127u) / 255u;
            out[y * ICON_THUMB_SIZE + x] =
                (uint16_t)(((red >> 3u) << 11u) | ((green >> 2u) << 5u) |
                           (blue >> 3u));
        }
    }
    return true;
}

static bool bmh_to_background(const uint8_t *bmh)
{
    if (rd16(bmh) != 0x0064u || rd32(bmh + 16u) != 432u ||
        rd32(bmh + 20u) != 240u || rd32(bmh + 32u) != 252u) return false;
    const uint8_t *palette = bmh + 36u;
    const uint8_t *pixels = palette + 252u * 4u;
    for (uint32_t i = 0; i < SCREEN_W * SCREEN_H; ++i) {
        uint32_t c = rd32(palette + (uint32_t)pixels[i] * 4u);
        uint8_t *d = s_background + i * 4u;
        d[0] = (uint8_t)c; d[1] = (uint8_t)(c >> 8);
        d[2] = (uint8_t)(c >> 16); d[3] = 0xffu;
    }
    return true;
}

static bool make_background(void)
{
    static uint8_t bmh[BMH_WP_BYTES];
    bool custom = false;
    if (hb_fs_size(WALLPAPER_FILE) == BMH_WP_BYTES &&
        hb_fs_read_chunked(WALLPAPER_FILE, bmh, BMH_WP_BYTES) == BMH_WP_BYTES)
        custom = bmh_to_background(bmh);
    uint32_t color = (uint32_t)hb_devcolor_get();
    if (color > 11u) color = 0u;
    if (!custom) {
        int choice = -1;
        char xml[4096];
        uint32_t n = hb_fs_read("/iPod_Control/Device/iPodSettings.xml", xml,
                                sizeof(xml) - 1u);
        if (n < sizeof(xml)) {
            xml[n] = '\0';
            char *p = 0;
            for (uint32_t j = 0; j + 11u <= n; ++j) {
                static const char tag[] = "<Wallpaper>";
                if (memcmp(xml + j, tag, sizeof(tag) - 1u) == 0) {
                    p = xml + j;
                    break;
                }
            }
            if (p) {
                p += 11;
                if (*p >= '0' && *p <= '9') choice = *p - '0';
            }
        }
        uint32_t id;
        if (choice >= 0 && choice <= 3) {
            const uint32_t base[] = {WP_COLOR_BASE_ID, WP_STRIPES_BASE_ID,
                                     WP_DOTS_BASE_ID, WP_RIPPLES_BASE_ID};
            id = base[choice] + color;
        } else {
            id = color == 1u ? WP_2012_GRAY_ID : WP_2012_BLACK_ID;
        }
        const themer_png_asset_t *asset = wallpaper_png(id);
        if (asset && decode_png(asset->png, asset->size, s_small_wallpaper, 60u, 108u)) {
            for (uint32_t y = 0; y < SCREEN_H; ++y) {
                uint32_t sy = y / 4u;
                for (uint32_t x = 0; x < SCREEN_W; ++x) {
                    uint32_t sx = x / 4u;
                    const uint8_t *s = s_small_wallpaper + (sy * 60u + sx) * 4u;
                    uint8_t *d = s_background + (y * SCREEN_W + x) * 4u;
                    d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 0xffu;
                }
            }
        } else {
            for (uint32_t i = 0; i < SCREEN_W * SCREEN_H; ++i) {
                s_background[i * 4u + 0u] = 0x55u;
                s_background[i * 4u + 1u] = 0x55u;
                s_background[i * 4u + 2u] = 0x55u;
                s_background[i * 4u + 3u] = 0xffu;
            }
        }
    }
    memset(&s_background_dsc, 0, sizeof(s_background_dsc));
    s_background_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_background_dsc.header.cf = LV_COLOR_FORMAT_XRGB8888;
    s_background_dsc.header.w = SCREEN_W;
    s_background_dsc.header.h = SCREEN_H;
    s_background_dsc.header.stride = SCREEN_W * 4u;
    s_background_dsc.data_size = SCREEN_W * SCREEN_H * 4u;
    s_background_dsc.data = s_background;
    return custom;
}

static bool existing_buffer(volatile uint32_t *entry, uint32_t id, uint8_t **out)
{
    uint32_t ptr = entry[0];
    if (!ptr || entry[1] != 0u || entry[2] != ICON_BYTES ||
        entry[3] != BMC_PINNED_REF || ptr < 0x08000000u || ptr >= 0x0c000000u)
        return false;
    uint8_t *b = (uint8_t *)(uintptr_t)ptr;
    if (rd32(b + 24u) != id || rd32(b + ICON_BYTES) != ICON_SAVED_MAGIC ||
        rd32(b + ICON_BYTES + 4u) != ICON_BYTES) return false;
    *out = b;
    return true;
}

static bool restore_live_item(icon_item_t *item)
{
    volatile uint32_t *entry = cache_entry(item->id);
    uint8_t *old = 0;
    if (!entry || !existing_buffer(entry, item->id, &old)) return true;
    __asm__ volatile("dmb sy" ::: "memory");
    entry[0] = rd32(old + ICON_BYTES + 8u);
    entry[1] = rd32(old + ICON_BYTES + 12u);
    entry[2] = rd32(old + ICON_BYTES + 16u);
    entry[3] = rd32(old + ICON_BYTES + 20u);
    __asm__ volatile("dmb sy" ::: "memory");
    return true;
}

static bool restore_live(int index)
{
    return index >= 0 && index < s_item_count &&
           restore_live_item(&s_items[index]);
}

static bool build_bmh_from_png(const char *path, uint32_t id,
                               uint8_t *bmh, uint8_t *pixels)
{
    if (!load_png_path(path, pixels, 112u, 112u)) return false;
    if (hb_fs_read(THEMER_ICON_FILE, bmh, 32u) != 32u ||
        rd32(bmh + 16u) != 112u || rd32(bmh + 20u) != 112u ||
        rd32(bmh + 28u) != ICON_BYTES - 32u) return false;
    wr32(bmh + 24u, id);
    memcpy(bmh + 32u, pixels, 112u * 112u * 4u);
    return true;
}

static bool install_live_bmh(int index, const uint8_t *source)
{
    icon_item_t *item = &s_items[index];
    volatile uint32_t *entry = cache_entry(item->id);
    uint8_t *old = 0;
    uint32_t orig_ptr, orig_off, orig_size, orig_ref;
    if (!entry) return false;
    if (existing_buffer(entry, item->id, &old)) {
        orig_ptr = rd32(old + ICON_BYTES + 8u);
        orig_off = rd32(old + ICON_BYTES + 12u);
        orig_size = rd32(old + ICON_BYTES + 16u);
        orig_ref = rd32(old + ICON_BYTES + 20u);
    } else {
        orig_ptr = entry[0]; orig_off = entry[1]; orig_size = entry[2]; orig_ref = entry[3];
        if (orig_ptr && (orig_ptr < 0x08000000u || orig_ptr >= 0x0c000000u)) return false;
        if (item->native && (!orig_off || orig_size != ICON_BYTES)) return false;
        if (!item->native && (orig_off != 0u || orig_size != 0u)) return false;
        if (orig_ref == BMC_PINNED_REF) return false;
    }
    uint8_t *buffer = old;
    if (!buffer) {
        if (hb_os_heap_largest() < ICON_ALLOC_BYTES) return false;
        buffer = hb_os_alloc(ICON_ALLOC_BYTES);
        if (!buffer) return false;
    }
    memcpy(buffer, source, ICON_BYTES);
    wr32(buffer + 24u, item->id);
    wr32(buffer + ICON_BYTES, ICON_SAVED_MAGIC);
    wr32(buffer + ICON_BYTES + 4u, ICON_BYTES);
    wr32(buffer + ICON_BYTES + 8u, orig_ptr);
    wr32(buffer + ICON_BYTES + 12u, orig_off);
    wr32(buffer + ICON_BYTES + 16u, orig_size);
    wr32(buffer + ICON_BYTES + 20u, orig_ref);
    __asm__ volatile("dmb sy" ::: "memory");
    entry[1] = 0u; entry[2] = ICON_BYTES;
    entry[0] = (uint32_t)(uintptr_t)buffer; entry[3] = BMC_PINNED_REF;
    __asm__ volatile("dmb sy" ::: "memory");
    return true;
}

static bool apply_staged(void)
{
    hb_fs_mkdir("/Data/Themer");
    hb_fs_mkdir("/Data/Themer/Settings");
    hb_fs_mkdir(ICON_STATE_DIR);
    bool needs_png = false;
    for (int i = 0; i < s_item_count; ++i)
        if (s_items[i].stage == 1u) { needs_png = true; break; }
    uint8_t *bmh = needs_png ? hb_os_alloc(ICON_ALLOC_BYTES) : 0;
    uint8_t *rgba = needs_png ? hb_os_alloc(112u * 112u * 4u) : 0;
    if (needs_png && (!bmh || !rgba)) {
        if (bmh) hb_os_free(bmh);
        if (rgba) hb_os_free(rgba);
        return false;
    }
    bool ok = true;
    for (int i = 0; i < s_item_count && ok; ++i) {
        icon_item_t *item = &s_items[i];
        if (item->stage == 0u) continue;
        char saved[ICON_PATH_SIZE];
        state_path(item, saved);
        if (item->stage == 2u) {
            if (hb_fs_size(saved) && !hb_fs_remove(saved)) { ok = false; break; }
            if (!restore_live(i)) { ok = false; break; }
        } else {
            if (!build_bmh_from_png(item->stage_path, item->id, bmh, rgba) ||
                !hb_fs_write(saved, bmh, ICON_BYTES) || !install_live_bmh(i, bmh)) {
                ok = false; break;
            }
        }
        item->stage = 0u;
        item->stage_path[0] = '\0';
    }
    if (rgba) hb_os_free(rgba);
    if (bmh) hb_os_free(bmh);
    if (ok) hb_silver_home_reload();
    return ok;
}

static void set_notice(const char *message)
{
    lv_strlcpy(s_notice, message, sizeof(s_notice));
    if (s_message) lv_label_set_text(s_message, s_notice);
}

static void clear_stage(void)
{
    for (int i = 0; i < s_item_count; ++i) {
        s_items[i].stage = 0u;
        s_items[i].stage_path[0] = '\0';
    }
}

static void show_icon_preview(void);
static void show_icon_picker(void);
static void show_batch_picker(void);

static void on_cancel(lv_event_t *event)
{
    (void)event;
    clear_stage();
    if (s_return_home) s_return_home();
}

static void on_apply(lv_event_t *event)
{
    (void)event;
    int staged = 0;
    for (int i = 0; i < s_item_count; ++i)
        if (s_items[i].stage) ++staged;
    if (!staged) set_notice("Choose icons first");
    else if (apply_staged()) set_notice("Icons saved");
    else set_notice("Apply failed");
    show_icon_preview();
}

static void on_batch(lv_event_t *event)
{
    (void)event;
    show_batch_picker();
}

static void on_tile(lv_event_t *event)
{
    int index = (int)(intptr_t)lv_event_get_user_data(event);
    if (index < 0 || index >= s_item_count) return;
    s_picker_item = index;
    s_notice[0] = '\0';
    s_batch_picker = false;
    s_picker_folder[0] = '\0';
    scan_picker();
    show_icon_picker();
}

static void on_change_page(lv_event_t *event)
{
    s_page = (int)(intptr_t)lv_event_get_user_data(event);
    if (s_page < 0) s_page = 0;
    int pages = (s_item_count + ICON_PAGE_SIZE - 1) / ICON_PAGE_SIZE;
    if (s_page >= pages) s_page = pages - 1;
    show_icon_preview();
}

static void on_page_swipe(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_GESTURE) return;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    int pages = (s_item_count + ICON_PAGE_SIZE - 1) / ICON_PAGE_SIZE;
    if (pages <= 1) return;
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir == LV_DIR_LEFT && s_page + 1 < pages) {
        ++s_page; s_transition_direction = -1;
    }
    else if (dir == LV_DIR_RIGHT && s_page > 0) {
        --s_page; s_transition_direction = 1;
    }
    else return;
    lv_indev_wait_release(indev);
    show_icon_preview();
}

static void animate_tile_x(void *object, int32_t x)
{
    lv_obj_set_x((lv_obj_t *)object, x);
}

static void header(lv_obj_t *screen, const char *title, void (*back)(lv_event_t *))
{
    lv_obj_t *bar = lv_obj_create(screen);
    lv_obj_set_size(bar, 240, 48); lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, col(0xf2f2f7), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar, 0, 0); lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *name = text(bar, title, 0x1c1c1e, &lv_font_montserrat_16);
    lv_obj_set_width(name, back ? 166 : 210);
    lv_obj_align(name, LV_ALIGN_CENTER, back ? 28 : 0, 0);
    if (back) {
        lv_obj_t *b = lv_button_create(bar); lv_obj_set_size(b, 62, 44);
        lv_obj_align(b, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
        lv_obj_set_style_shadow_width(b, 0, 0); lv_obj_set_style_border_width(b, 0, 0);
        lv_obj_add_event_cb(b, back, LV_EVENT_CLICKED, NULL);
        lv_obj_t *arrow = text(b, LV_SYMBOL_LEFT, 0x007aff, &lv_font_montserrat_16);
        lv_obj_center(arrow);
    }
    lv_obj_t *line = lv_obj_create(bar); lv_obj_set_size(line, 240, 1);
    lv_obj_align(line, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(line, col(0xd1d1d6), 0);
    lv_obj_set_style_border_width(line, 0, 0);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
}

static void add_background(void)
{
    bool custom = make_background();
    lv_obj_t *image = lv_image_create(s_screen);
    lv_image_set_src(image, &s_background_dsc);
    lv_obj_set_pos(image, 0, 0); lv_obj_set_size(image, SCREEN_W, SCREEN_H);
    lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    (void)custom;
}

static void add_tile(int index, int local)
{
    int col_n = local % 2, row = local / 2;
    lv_obj_t *tile = lv_obj_create(s_screen);
    int target_x = 2 + col_n * 120;
    lv_obj_set_size(tile, 116, 116);
    lv_obj_set_pos(tile, target_x - s_transition_direction * 24, 36 + row * 116);
    lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(tile, 0, 0); lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_set_style_shadow_width(tile, 0, 0);
    lv_obj_set_style_shadow_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_GESTURE_BUBBLE);
    if (s_transition_direction) {
        lv_anim_t animation;
        lv_anim_init(&animation);
        lv_anim_set_var(&animation, tile);
        lv_anim_set_values(&animation, target_x - s_transition_direction * 24,
                           target_x);
        lv_anim_set_time(&animation, 130);
        lv_anim_set_exec_cb(&animation, animate_tile_x);
        lv_anim_start(&animation);
    }
    lv_obj_add_event_cb(tile, on_tile, LV_EVENT_CLICKED, (void *)(intptr_t)index);

    memset(&s_thumb_dsc[local], 0, sizeof(s_thumb_dsc[local]));
    s_thumb_dsc[local].header.magic = LV_IMAGE_HEADER_MAGIC;
    s_thumb_dsc[local].header.cf = LV_COLOR_FORMAT_RGB565;
    s_thumb_dsc[local].header.w = ICON_THUMB_SIZE;
    s_thumb_dsc[local].header.h = ICON_THUMB_SIZE;
    s_thumb_dsc[local].header.stride = ICON_THUMB_SIZE * 2u;
    s_thumb_dsc[local].data_size = sizeof(s_thumb[local]);
    if (!render_icon_thumb(index, local, s_thumb[local]))
        memset(s_thumb[local], 0, sizeof(s_thumb[local]));
    s_thumb_dsc[local].data = (const uint8_t *)s_thumb[local];
    lv_obj_t *image = lv_image_create(tile);
    lv_image_set_src(image, &s_thumb_dsc[local]);
    lv_obj_set_size(image, ICON_THUMB_SIZE, ICON_THUMB_SIZE);
    lv_obj_align(image, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_shadow_width(image, 0, 0);
    lv_obj_set_style_shadow_opa(image, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(image, LV_OBJ_FLAG_GESTURE_BUBBLE);

    lv_obj_t *label = text(tile, s_items[index].name, 0xffffff, &lv_font_montserrat_12);
    lv_obj_set_size(label, 114, 16);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    /* Keep the title below the full image canvas so it cannot cover any of
       the icon artwork */
    lv_obj_set_pos(label, 1, ICON_THUMB_SIZE);
    lv_obj_add_flag(label, LV_OBJ_FLAG_GESTURE_BUBBLE);
}

static void show_icon_preview(void)
{
    lv_obj_clean(s_screen); s_message = NULL; s_apply_button = NULL;
    lv_obj_set_style_bg_color(s_screen, col(0x202020), 0);
    add_background();
    lv_obj_t *top = lv_obj_create(s_screen);
    lv_obj_set_size(top, 240, 36); lv_obj_set_pos(top, 0, 0);
    lv_obj_set_style_bg_color(top, col(0xf2f2f7), 0);
    lv_obj_set_style_bg_opa(top, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(top, 0, 0); lv_obj_set_style_pad_all(top, 0, 0);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(top, LV_OBJ_FLAG_GESTURE_BUBBLE);

    lv_obj_t *batch = lv_button_create(top);
    lv_obj_set_size(batch, 224, 30); lv_obj_align(batch, LV_ALIGN_CENTER, 0, 0);
    button_style(batch, false);
    lv_obj_add_flag(batch, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(batch, on_batch, LV_EVENT_CLICKED, NULL);
    lv_obj_t *batch_label = text(batch, s_notice[0] ? s_notice : "Choose Icon Pack", 0x007aff,
                                 &lv_font_montserrat_14);
    lv_obj_set_width(batch_label, 214);
    lv_label_set_long_mode(batch_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(batch_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(batch_label);

    int pages = (s_item_count + ICON_PAGE_SIZE - 1) / ICON_PAGE_SIZE;
    if (pages < 1) pages = 1;
    if (s_page >= pages) s_page = pages - 1;
    int start = s_page * ICON_PAGE_SIZE;
    int end = start + ICON_PAGE_SIZE;
    if (end > s_item_count) end = s_item_count;
    for (int i = start; i < end; ++i) add_tile(i, i - start);

    int dot_w = 6, gap = 7, total_w = pages * dot_w + (pages - 1) * gap;
    int x0 = (240 - total_w) / 2;
    for (int p = 0; p < pages; ++p) {
        lv_obj_t *dot = lv_button_create(s_screen);
        lv_obj_set_size(dot, dot_w, dot_w); lv_obj_set_pos(dot, x0 + p * (dot_w + gap), 384);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, col(p == s_page ? 0xffffff : 0x89909a), 0);
        lv_obj_set_style_border_width(dot, 0, 0); lv_obj_set_style_pad_all(dot, 0, 0);
        lv_obj_set_style_shadow_width(dot, 0, 0);
        lv_obj_add_event_cb(dot, on_change_page, LV_EVENT_CLICKED, (void *)(intptr_t)p);
    }
    s_transition_direction = 0;

    lv_obj_t *bar = lv_obj_create(s_screen);
    lv_obj_set_size(bar, 240, 42); lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(bar, col(0xffffff), 0);
    lv_obj_set_style_bg_opa(bar, (lv_opa_t)191, 0);
    lv_obj_set_style_border_width(bar, 0, 0); lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *cancel = lv_button_create(bar); lv_obj_set_size(cancel, 104, 38);
    lv_obj_align(cancel, LV_ALIGN_LEFT_MID, 8, 0); button_style(cancel, false);
    lv_obj_add_event_cb(cancel, on_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cancel_label = text(cancel, "Cancel", 0x007aff, &lv_font_montserrat_16);
    lv_obj_center(cancel_label);
    s_apply_button = lv_button_create(bar); lv_obj_set_size(s_apply_button, 104, 38);
    lv_obj_align(s_apply_button, LV_ALIGN_RIGHT_MID, -8, 0); button_style(s_apply_button, true);
    lv_obj_add_event_cb(s_apply_button, on_apply, LV_EVENT_CLICKED, NULL);
    lv_obj_t *apply_label = text(s_apply_button, "Apply", 0xffffff, &lv_font_montserrat_16);
    lv_obj_center(apply_label);
}

static bool stem_matches(const char *filename, const char *app);

static bool picker_name_precedes(const char *name, bool is_folder,
                                 const char *other, bool other_folder)
{
    if (is_folder != other_folder) return is_folder;
    if (!is_folder && !s_batch_picker && s_picker_item >= 0 &&
        s_picker_item < s_item_count) {
        const char *app = s_items[s_picker_item].name;
        bool matches = stem_matches(name, app);
        bool other_matches = stem_matches(other, app);
        if (matches != other_matches) return matches;
    }
    int cmp = name_compare(name, other);
    return cmp ? cmp < 0 : strcmp(name, other) < 0;
}

static void sort_picker(void)
{
    for (int i = 1; i < s_picker_count; ++i) {
        char name[PICKER_NAME_SIZE]; memcpy(name, s_picker_names[i], sizeof(name));
        bool folder = s_picker_is_folder[i]; int j = i;
        while (j > 0 && picker_name_precedes(name, folder,
                                              s_picker_names[j - 1],
                                              s_picker_is_folder[j - 1])) {
            memcpy(s_picker_names[j], s_picker_names[j - 1], PICKER_NAME_SIZE);
            s_picker_is_folder[j] = s_picker_is_folder[j - 1]; --j;
        }
        memcpy(s_picker_names[j], name, sizeof(name));
        s_picker_is_folder[j] = folder;
    }
}

static void picker_dir_path(char out[192])
{
    if (s_picker_folder[0]) lv_snprintf(out, 192, ICON_DIR "/%s", s_picker_folder);
    else lv_strlcpy(out, ICON_DIR, 192);
}

static void scan_picker(void)
{
    s_picker_count = 0; hb_fs_mkdir("/Data/Themer"); hb_fs_mkdir(ICON_DIR);
    hb_dir_t dir; char name[PICKER_NAME_SIZE]; bool is_dir = false;
    char path[192]; picker_dir_path(path);
    if (!hb_fs_dir_open(&dir, path, false)) return;
    while (s_picker_count < PICKER_ITEMS_MAX &&
           hb_fs_dir_next(&dir, name, sizeof(name), &is_dir)) {
        if (name[0] == '.' || (s_batch_picker && !is_dir) || (!is_dir && !ends_png(name))) continue;
        if (!name[0] || strlen(name) >= PICKER_NAME_SIZE) continue;
        int at = s_picker_count++;
        lv_strlcpy(s_picker_names[at], name, sizeof(s_picker_names[at]));
        s_picker_is_folder[at] = is_dir;
    }
    hb_fs_dir_close(&dir);
    sort_picker();
}

static void on_picker_back(lv_event_t *event)
{
    (void)event;
    if (s_picker_folder[0] && !s_batch_picker) {
        char *slash = 0;
        for (char *p = s_picker_folder; *p; ++p) if (*p == '/') slash = p;
        if (slash) *slash = '\0'; else s_picker_folder[0] = '\0';
        scan_picker(); show_icon_picker();
    } else {
        show_icon_preview();
    }
}

static bool stem_matches(const char *filename, const char *app)
{
    size_t n = strlen(filename);
    if (n < 5u || !ends_png(filename)) return false;
    n -= 4u;
    if (strlen(app) != n) return false;
    for (size_t i = 0; i < n; ++i)
        if (fold_ascii(filename[i]) != fold_ascii(app[i])) return false;
    return true;
}

static bool pack_name_matches(const char *filename, const char *app)
{
    return stem_matches(filename, app);
}

static uint16_t *picker_thumb_pixels(uint32_t slot)
{
    /* s_thumb is unused while the single app picker is visible */
    return (uint16_t *)s_thumb + slot * PICKER_THUMB_SIZE * PICKER_THUMB_SIZE;
}

static void on_picker_item(lv_event_t *event)
{
    int index = (int)(intptr_t)lv_event_get_user_data(event);
    if (index < 0 || index >= s_picker_count) return;
    if (s_picker_is_folder[index]) {
        size_t used = strlen(s_picker_folder), add = strlen(s_picker_names[index]);
        if (s_batch_picker || used + add + (used ? 1u : 0u) >= sizeof(s_picker_folder)) return;
        if (used) s_picker_folder[used++] = '/';
        memcpy(s_picker_folder + used, s_picker_names[index], add + 1u);
        scan_picker(); show_icon_picker(); return;
    }
    char directory[192], full[ICON_PATH_SIZE]; picker_dir_path(directory);
    lv_snprintf(full, sizeof(full), "%s/%s", directory, s_picker_names[index]);
    if (s_picker_item < 0 || s_picker_item >= s_item_count) return;
    icon_item_t *item = &s_items[s_picker_item];
    item->stage = 1u; lv_strlcpy(item->stage_path, full, sizeof(item->stage_path));
    show_icon_preview();
}

static void on_picker_reset(lv_event_t *event)
{
    (void)event;
    if (s_picker_item < 0 || s_picker_item >= s_item_count) return;
    icon_item_t *item = &s_items[s_picker_item];
    item->stage = 2u; item->stage_path[0] = '\0';
    show_icon_preview();
}

static void on_batch_reset(lv_event_t *event)
{
    (void)event;
    for (int i = 0; i < s_item_count; ++i) {
        s_items[i].stage = 2u;
        s_items[i].stage_path[0] = '\0';
    }
    lv_strlcpy(s_notice, "All icons set to default", sizeof(s_notice));
    show_icon_preview();
}

static void batch_folder(int folder_index)
{
    char folder[96]; lv_strlcpy(folder, s_picker_names[folder_index], sizeof(folder));
    char directory[192]; lv_snprintf(directory, sizeof(directory), ICON_DIR "/%s", folder);
    hb_dir_t dir; bool is_dir = false; char name[PICKER_NAME_SIZE];
    if (!hb_fs_dir_open(&dir, directory, false)) return;
    int changed = 0;
    while (hb_fs_dir_next(&dir, name, sizeof(name), &is_dir)) {
        if (is_dir || !ends_png(name)) continue;
        for (int i = 0; i < s_item_count; ++i) {
            if (!pack_name_matches(name, s_items[i].name)) continue;
            char full[ICON_PATH_SIZE]; lv_snprintf(full, sizeof(full), "%s/%s", directory, name);
            s_items[i].stage = 1u; lv_strlcpy(s_items[i].stage_path, full,
                                               sizeof(s_items[i].stage_path));
            ++changed; break;
        }
    }
    hb_fs_dir_close(&dir);
    if (!changed) set_notice("No app names matched");
    else lv_snprintf(s_notice, sizeof(s_notice), "%d icons ready", changed);
    show_icon_preview();
}

static void on_batch_item(lv_event_t *event)
{
    int index = (int)(intptr_t)lv_event_get_user_data(event);
    if (index >= 0 && index < s_picker_count && s_picker_is_folder[index])
        batch_folder(index);
}

static void refresh_picker_thumbs(lv_obj_t *list)
{
    if (s_batch_picker || !list) return;
    int first = lv_obj_get_scroll_y(list) / 55;
    if (first < 0) first = 0;
    if (first == s_picker_thumb_first) return;
    s_picker_thumb_first = first;
    char directory[192], full[ICON_PATH_SIZE];
    picker_dir_path(directory);
    int end = first + (int)PICKER_THUMB_SLOTS;
    if (end > s_picker_count) end = s_picker_count;
    for (int i = first; i < end; ++i) {
        if (s_picker_is_folder[i]) continue;
        lv_snprintf(full, sizeof(full), "%s/%s", directory, s_picker_names[i]);
        uint16_t *thumb = picker_thumb_pixels((uint32_t)i % PICKER_THUMB_SLOTS);
        if (!load_png_path(full, s_small_wallpaper, PICKER_THUMB_SIZE,
                           PICKER_THUMB_SIZE)) {
            for (uint32_t p = 0; p < PICKER_THUMB_SIZE * PICKER_THUMB_SIZE; ++p)
                thumb[p] = 0xffffu;
            continue;
        }
        for (uint32_t p = 0; p < PICKER_THUMB_SIZE * PICKER_THUMB_SIZE; ++p) {
            const uint8_t *src = s_small_wallpaper + p * 4u;
            uint32_t a = src[3];
            uint32_t r = (src[0] * a + 255u * (255u - a) + 127u) / 255u;
            uint32_t g = (src[1] * a + 255u * (255u - a) + 127u) / 255u;
            uint32_t b = (src[2] * a + 255u * (255u - a) + 127u) / 255u;
            thumb[p] = (uint16_t)(((r >> 3u) << 11u) |
                                  ((g >> 2u) << 5u) | (b >> 3u));
        }
    }
}

static void picker_scroll_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_SCROLL)
        refresh_picker_thumbs(lv_event_get_target(event));
}

static void show_icon_picker(void)
{
    lv_obj_clean(s_screen); s_message = NULL; s_apply_button = NULL;
    lv_obj_set_style_bg_color(s_screen, col(0xf2f2f7), 0);
    const char *title = s_batch_picker ? "Choose Icon Folder" :
                        (s_picker_folder[0] ? s_picker_folder : "Icons");
    header(s_screen, title, on_picker_back);
    if (!s_batch_picker) {
        lv_obj_t *reset = lv_button_create(s_screen);
        lv_obj_set_size(reset, 224, 44); lv_obj_align(reset, LV_ALIGN_TOP_MID, 0, 54);
        button_style(reset, false); lv_obj_add_event_cb(reset, on_picker_reset, LV_EVENT_CLICKED, NULL);
        lv_obj_t *label = text(reset, "Reset to Default", 0xff3b30, &lv_font_montserrat_16);
        lv_obj_center(label);
    } else {
        lv_obj_t *reset = lv_button_create(s_screen);
        lv_obj_set_size(reset, 224, 44); lv_obj_align(reset, LV_ALIGN_TOP_MID, 0, 54);
        button_style(reset, false);
        lv_obj_add_event_cb(reset, on_batch_reset, LV_EVENT_CLICKED, NULL);
        lv_obj_t *label = text(reset, "Reset to Default", 0xff3b30,
                               &lv_font_montserrat_16);
        lv_obj_center(label);
    }
    lv_obj_t *list = lv_obj_create(s_screen);
    lv_obj_set_size(list, 240, 322);
    lv_obj_set_pos(list, 0, 108);
    lv_obj_set_style_bg_color(list, col(0xf2f2f7), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(list, 0, 0); lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 1, 0); lv_obj_set_scroll_dir(list, LV_DIR_VER);
    s_picker_thumb_first = -1;
    for (uint32_t i = 0; i < PICKER_THUMB_SLOTS; ++i) {
        lv_image_dsc_t *dsc = &s_picker_thumb_dsc[i];
        memset(dsc, 0, sizeof(*dsc));
        dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
        dsc->header.cf = LV_COLOR_FORMAT_RGB565;
        dsc->header.w = PICKER_THUMB_SIZE;
        dsc->header.h = PICKER_THUMB_SIZE;
        dsc->header.stride = PICKER_THUMB_SIZE * 2u;
        dsc->data_size = PICKER_THUMB_SIZE * PICKER_THUMB_SIZE * sizeof(uint16_t);
        dsc->data = (const uint8_t *)picker_thumb_pixels(i);
    }
    refresh_picker_thumbs(list);
    lv_obj_add_event_cb(list, picker_scroll_cb, LV_EVENT_SCROLL, NULL);
    if (!s_picker_count) {
        lv_obj_t *empty = text(list, s_batch_picker ? "No icon folders found" : "No PNG icons found",
                              0x8e8e93, &lv_font_montserrat_16);
        lv_obj_align(empty, LV_ALIGN_TOP_MID, 0, 32); return;
    }
    for (int i = 0; i < s_picker_count; ++i) {
        lv_obj_t *row = lv_button_create(list);
        lv_obj_set_size(row, 240, 54); lv_obj_set_pos(row, 0, i * 55);
        lv_obj_set_style_radius(row, 0, 0); lv_obj_set_style_bg_color(row, col(0xffffff), 0);
        lv_obj_set_style_bg_color(row, col(0xe5e5ea), LV_STATE_PRESSED);
        lv_obj_set_style_border_width(row, 0, 0); lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_add_event_cb(row, s_batch_picker ? on_batch_item : on_picker_item,
                            LV_EVENT_CLICKED, (void *)(intptr_t)i);
        if (!s_picker_is_folder[i]) {
            lv_obj_t *image = lv_image_create(row);
            lv_image_set_src(image, &s_picker_thumb_dsc[(uint32_t)i % PICKER_THUMB_SLOTS]);
            lv_obj_set_size(image, PICKER_THUMB_SIZE, PICKER_THUMB_SIZE);
            lv_obj_align(image, LV_ALIGN_LEFT_MID, 13, 0);
            lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        } else {
            lv_obj_t *symbol = text(row,
                s_picker_is_folder[i] ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_IMAGE,
                s_picker_is_folder[i] ? 0x007aff : 0x8e8e93,
                &lv_font_montserrat_20);
            lv_obj_set_width(symbol, 42);
            lv_obj_set_style_text_align(symbol, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_align(symbol, LV_ALIGN_LEFT_MID, 8, 0);
        }
        lv_obj_t *name = text(row, s_picker_names[i], 0x1c1c1e, &lv_font_montserrat_14);
        lv_obj_set_width(name, 168); lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 60, 0);
        if (s_picker_is_folder[i]) {
            lv_obj_t *arrow = text(row, LV_SYMBOL_RIGHT, 0x8e8e93, &lv_font_montserrat_14);
            lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -10, 0);
        }
    }
}

static void show_batch_picker(void)
{
    s_notice[0] = '\0'; s_batch_picker = true; s_picker_folder[0] = '\0';
    scan_picker(); show_icon_picker();
}

void themer_icons_open(lv_obj_t *screen, void (*return_home)(void))
{
    if (!screen) return;
    s_screen = screen; s_return_home = return_home; s_page = 0;
    memset(s_items, 0, sizeof(s_items));
    if (s_gesture_screen != screen) {
        lv_obj_add_event_cb(s_screen, on_page_swipe, LV_EVENT_GESTURE, NULL);
        s_gesture_screen = screen;
    }
    scan_apps(); clear_stage();
    s_picker_item = -1;
    show_icon_preview();
}

/* App icon preview, selection, live cache replacement and saved icon state.
 * This module is separate from the established wallpaper picker/renderer */

#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_silver_res.h"
#include "hb_sysfx.h"
#include "lvgl/lvgl.h"
#include "themer_memory.h"
#include "themer_png.h"
#include "themer_jpg.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern const lv_font_t lv_font_montserrat_12;

#define ICON_DIR          "/Data/Themer/Icons"
#define ICON_STATE_DIR    "/Data/Themer/Settings/Icons"
#define HOME_STATE_FILE   "/iPod_Control/Device/IconState.plist"
#define APP_DIR           "/Apps"
#define THEMER_ICON_FILE  "/Apps/Themer.nanoapp/icon.bin"
#define PREVIEW_DIR       "/Apps/Themer.nanoapp/Previews"
#define BMC_THIS          0x089a78d0u
#define BMC_ENTRY_WORDS   6u
#define BMC_PINNED_REF    0x00010000u
#define ICON_BYTES        (32u + 112u * 112u * 4u)
#define ICON_ALLOC_BYTES  (ICON_BYTES + 24u)
#define ICON_SAVED_MAGIC  0x31434954u /* TIC1 */
#define ICON_COUNT_MAX    64
#define ICON_PAGE_SIZE    6
#define ICON_THUMB_SIZE   86
#define ICON_LABEL_HEIGHT 30
#define PICKER_THUMB_SIZE 32u
#define PICKER_THUMB_SLOTS 7u
#define PICKER_ITEMS_MAX  64
#define VISIBILITY_MAX    96
#define HIDDEN_APP_FILE   "/Data/Themer/Settings/hidden_apps.txt"
#define HIDDEN_TEXT_MAX   4096u
#define PICKER_NAME_SIZE  96
#define ICON_PATH_SIZE    288
#define SCREEN_W          240u
#define SCREEN_H          432u
#define WALLPAPER_FILE    "/Data/Themer/applied.bmh"
#define BMH_WP_BYTES      (32u + 4u + 252u * 4u + 240u * 432u)
#define SMALL_WP_W        60u
#define SMALL_WP_H        108u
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
    uint8_t stage; /* 0 unchanged, 1 use selected picture, 2 reset */
    char stage_path[ICON_PATH_SIZE];
} icon_item_t;

typedef struct {
    char sbid[24];
    char name[64];
    uint8_t hidden;
} app_visibility_t;

typedef struct {
    app_visibility_t items[VISIBILITY_MAX];
    char hidden_text[HIDDEN_TEXT_MAX + 1u];
    uint32_t hidden_len, count;
} visibility_space_t;

/* Everything the icon screens show, in the screen's block (themer_memory.h). NULL while they are closed */
typedef struct {
    icon_item_t items[ICON_COUNT_MAX];
    char picker_names[PICKER_ITEMS_MAX][PICKER_NAME_SIZE];
    bool picker_is_folder[PICKER_ITEMS_MAX];
    uint8_t picker_thumb_ready[PICKER_ITEMS_MAX];
    /* The grid and the picker never show at the same time.  The picker
     * keeps every thumbnail, so scrolling does not decode the same icons
     * again at each row. */
    union {
        uint16_t grid[ICON_PAGE_SIZE][ICON_THUMB_SIZE * ICON_THUMB_SIZE];
        uint16_t picker[PICKER_ITEMS_MAX][PICKER_THUMB_SIZE * PICKER_THUMB_SIZE];
        visibility_space_t visibility;
    } thumbs;
    /* One pre-rendered neighbouring page makes the next swipe instant. */
    uint16_t prefetch[ICON_PAGE_SIZE][ICON_THUMB_SIZE * ICON_THUMB_SIZE];
    enum { WALLPAPER_NONE, WALLPAPER_BMH, WALLPAPER_SMALL } wallpaper_kind;
    union {
        uint8_t bmh[BMH_WP_BYTES];                      /* the applied wallpaper's file */
        uint8_t small[SMALL_WP_W * SMALL_WP_H * 4u];    /* a stock one at quarter size */
    } wallpaper;
} icon_space_t;
static icon_space_t *s_space;
#define s_items            (s_space->items)
#define s_picker_names     (s_space->picker_names)
#define s_picker_is_folder (s_space->picker_is_folder)
#define s_thumb            (s_space->thumbs.grid)
#define s_picker_thumbs    (s_space->thumbs.picker)
static int s_item_count;
static int s_page;
static int s_transition_direction;
static lv_image_dsc_t s_thumb_dsc[ICON_PAGE_SIZE];
static lv_obj_t *s_screen;
static lv_obj_t *s_gesture_screen;
static lv_obj_t *s_message;
static lv_obj_t *s_apply_button;
static void (*s_return_home)(void);
static bool s_batch_picker;
static bool s_visibility_mode;
static int s_picker_item;
static char s_picker_folder[128];
static int s_picker_count;
static lv_image_dsc_t s_picker_thumb_dsc[PICKER_ITEMS_MAX];
static int s_picker_thumb_first = -1;
static int s_prefetch_page = -1, s_prefetch_wanted = -1;
static lv_timer_t *s_prefetch_timer;
static bool s_show_prefetched;
static char s_notice[96];

static bool existing_buffer(volatile uint32_t *entry, uint32_t id, uint8_t **out);
static void scan_picker(void);
static bool visibility_hidden(const char *id);
static void visibility_add_item(const char *id, const char *name, bool hidden);
static void prefetch_cancel(void);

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

static bool ends_jpg(const char *name)
{
    size_t n = strlen(name);
    if (n >= 4u && name[n - 4] == '.' &&
        fold_ascii(name[n - 3]) == 'j' && fold_ascii(name[n - 2]) == 'p' &&
        fold_ascii(name[n - 1]) == 'g') return true;
    return n >= 5u && name[n - 5] == '.' &&
           fold_ascii(name[n - 4]) == 'j' && fold_ascii(name[n - 3]) == 'p' &&
           fold_ascii(name[n - 2]) == 'e' && fold_ascii(name[n - 1]) == 'g';
}

static bool ends_image(const char *name)
{
    return ends_png(name) || ends_jpg(name);
}

/* Extension length of a supported icon image, or 0. */
static size_t image_stem_length(const char *name)
{
    size_t n = strlen(name);
    if (ends_png(name) || (n >= 4u && ends_jpg(name) && name[n - 4] == '.')) return n - 4u;
    if (n >= 5u && ends_jpg(name) && name[n - 5] == '.') return n - 5u;
    return 0;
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

/* Lists too large for the UI task's stack */
typedef struct {
    char home[ICON_COUNT_MAX][32];
    char folders[ICON_COUNT_MAX][64];
    struct {
        char name[64], sbid[24];
        uint32_t id;
        int folder;
    } app[ICON_COUNT_MAX];
} scan_t;

static void scan_apps(void)
{
    s_item_count = 0;
    scan_t *scan = hb_os_alloc(sizeof(*scan));
    if (!scan) return;
    memset(scan, 0, sizeof(*scan));
    int home_count = home_ids(scan->home);

    int folder_count = 0;
    hb_dir_t dir;
    bool is_dir = false;
    char name[96];
    if ((home_count || s_visibility_mode) && hb_fs_dir_open(&dir, APP_DIR, false)) {
        while (folder_count < ICON_COUNT_MAX &&
               hb_fs_dir_next(&dir, name, sizeof(name), &is_dir)) {
            size_t n = strlen(name);
            if (!is_dir || n < 9u || n >= 64u || name[0] == '.' ||
                !name_equal(name + n - 8u, ".nanoapp")) continue;
            lv_strlcpy(scan->folders[folder_count++], name, sizeof(scan->folders[0]));
        }
        hb_fs_dir_close(&dir);
    }
    sort_folders(scan->folders, folder_count);

    volatile uint32_t *head = (volatile uint32_t *)BMC_THIS;
    uint32_t cache_first = head[0], cache_count = head[1];
    /* The resident reserves 64 lazy icon entries before registering apps */
    uint32_t icon_first = cache_count >= 64u ? cache_first + cache_count - 64u : 0u;
    int app_count = 0, app_index = 0;
    for (int i = 0; i < folder_count; ++i) {
        const char *folder = scan->folders[i];
        if (!parse_manifest(folder, scan->app[app_count].name, sizeof(scan->app[0].name),
                            scan->app[app_count].sbid, sizeof(scan->app[0].sbid))) continue;
        size_t name_len = strlen(folder) - 8u;
        memcpy(scan->app[app_count].name, folder, name_len);
        scan->app[app_count].name[name_len] = '\0';
        uint32_t id = icon_first ? icon_first + (uint32_t)app_index : 0u;
        ++app_index;
        if (!id || !cache_entry(id)) continue;
        scan->app[app_count].id = id;
        scan->app[app_count++].folder = i;
    }

    for (int h = 0; h < home_count; ++h) {
        const char *sbid = scan->home[h];
        icon_item_t *item = &s_items[s_item_count];
        memset(item, 0, sizeof(*item));
        for (uint32_t n = 0; n < sizeof(s_native_order) / sizeof(s_native_order[0]); ++n) {
            if (strcmp(sbid, s_native_order[n].sbid) != 0 ||
                !stock_icon_available(s_native_order[n].id)) continue;
            item->id = s_native_order[n].id; item->native = true;
            lv_strlcpy(item->name, s_native_order[n].name, sizeof(item->name));
            break;
        }
        for (int a = 0; !item->native && a < app_count; ++a) {
            if (strcmp(sbid, scan->app[a].sbid) != 0) continue;
            item->id = scan->app[a].id;
            lv_strlcpy(item->name, scan->app[a].name, sizeof(item->name));
            lv_strlcpy(item->folder, scan->folders[scan->app[a].folder], sizeof(item->folder));
            break;
        }
        if (!item->id) continue;
        lv_strlcpy(item->sbid, sbid, sizeof(item->sbid));
        ++s_item_count;
    }
    if (s_visibility_mode) {
        visibility_space_t *v = &s_space->thumbs.visibility;
        v->count = 0;
        for (uint32_t n = 0; n < sizeof(s_native_order) / sizeof(s_native_order[0]); ++n)
            if (stock_icon_available(s_native_order[n].id))
                visibility_add_item(s_native_order[n].sbid, s_native_order[n].name,
                                    visibility_hidden(s_native_order[n].sbid));
        for (int a = 0; a < app_count; ++a)
            visibility_add_item(scan->app[a].sbid, scan->app[a].name,
                                visibility_hidden(scan->app[a].sbid));
    }
    hb_os_free(scan);
}

/* A picture fitted into width x height without changing its shape; the rest stays transparent */
typedef struct {
    uint8_t *rgba;
    uint32_t w, h, width, fit_w, fit_h, left, top;
} fit_t;

static void fit_row(const unsigned char *row, unsigned row_index, unsigned width,
                    unsigned x_start, unsigned y_start, unsigned x_step, unsigned y_step,
                    const themer_png_mode_t *mode, void *context)
{
    const fit_t *fit = (const fit_t *)context;
    (void)row_index; (void)width; (void)y_step;
    uint32_t y = (y_start * fit->fit_h + fit->h - 1u) / fit->h;
    for (; y < fit->fit_h && y * fit->h / fit->fit_h == y_start; ++y) {
        uint8_t *line = fit->rgba + ((y + fit->top) * fit->width + fit->left) * 4u;
        for (uint32_t x = 0; x < fit->fit_w; ++x) {
            uint32_t sx = x * fit->w / fit->fit_w;
            if (sx < x_start || (sx - x_start) % x_step) continue;
            uint8_t pixel[4];
            themer_lodepng_raw_pixel(row, (sx - x_start) / x_step, mode, pixel);
            uint8_t *d = line + x * 4u;
            d[0] = pixel[2]; d[1] = pixel[1]; d[2] = pixel[0]; d[3] = pixel[3];
        }
    }
}

static bool decode_png(uint8_t *png, uint32_t size, uint8_t *rgba,
                       uint32_t width, uint32_t height)
{
    if (memcmp(png, "\x89PNG\r\n\x1a\n", 8u) != 0) return false;
    fit_t fit = {.rgba = rgba, .width = width, .fit_w = width, .fit_h = height};
    fit.w = ((uint32_t)png[16] << 24) | ((uint32_t)png[17] << 16) |
            ((uint32_t)png[18] << 8) | png[19];
    fit.h = ((uint32_t)png[20] << 24) | ((uint32_t)png[21] << 16) |
            ((uint32_t)png[22] << 8) | png[23];
    /* Keep the old icon limit. Row decoding saves memory for a big image,
     * but an oversized icon would still spend far too long in the UI. */
    if (!fit.w || !fit.h || fit.w > 2048u || fit.h > 2048u ||
        (uint64_t)fit.w * fit.h > 1048576u) return false;
    if (fit.w * height > fit.h * width) fit.fit_h = fit.h * width / fit.w;
    else fit.fit_w = fit.w * height / fit.h;
    if (!fit.fit_w) fit.fit_w = 1u;
    if (!fit.fit_h) fit.fit_h = 1u;
    fit.left = (width - fit.fit_w) / 2u;
    fit.top = (height - fit.fit_h) / 2u;
    memset(rgba, 0, width * height * 4u);
    (void)themer_png_join_idat(png, &size);
    themer_png_mode_t mode;
    return themer_lodepng_decode_rows(png, size, &mode, fit_row, &fit) == 0u;
}

typedef struct {
    uint8_t *rgb;                   /* upright RGB at the decoded size */
    uint32_t w, h, out_w, out_h;
    int orient;
} icon_jpeg_t;

static void icon_jpeg_row(void *context, const uint8_t *rgba, uint32_t y)
{
    icon_jpeg_t *jpg = (icon_jpeg_t *)context;
    for (uint32_t x = 0; x < jpg->w; ++x) {
        uint32_t right = jpg->w - 1u - x, below = jpg->h - 1u - y, dx, dy;
        switch (jpg->orient) {
        case 2: dx = right; dy = y; break;
        case 3: dx = right; dy = below; break;
        case 4: dx = x; dy = below; break;
        case 5: dx = y; dy = x; break;
        case 6: dx = below; dy = x; break;
        case 7: dx = below; dy = right; break;
        case 8: dx = y; dy = right; break;
        default: dx = x; dy = y; break;
        }
        uint8_t *d = jpg->rgb + ((size_t)dy * jpg->out_w + dx) * 3u;
        d[0] = rgba[4u * x + 2u];
        d[1] = rgba[4u * x + 1u];
        d[2] = rgba[4u * x];
    }
}

/* Decode an icon at the smallest JPEG size that still covers its target. */
static bool decode_jpg(uint8_t *file, uint32_t size, uint8_t *rgba,
                       uint32_t width, uint32_t height)
{
    themer_jpg_info_t info;
    if (themer_jpg_info(file, size, &info) != THEMER_JPG_OK) return false;
    if (info.w > 2048u || info.h > 2048u ||
        (uint64_t)info.w * info.h > 1048576u) return false;

    bool sideways = info.orient >= 5;
    uint32_t full_w = sideways ? info.h : info.w;
    uint32_t full_h = sideways ? info.w : info.h;
    uint32_t n = 1u;
    while (n < 8u && (((full_w * n + 7u) / 8u) < width ||
                      ((full_h * n + 7u) / 8u) < height)) n *= 2u;

    icon_jpeg_t jpg;
    memset(&jpg, 0, sizeof(jpg));
    jpg.w = (info.w * n + 7u) / 8u;
    jpg.h = (info.h * n + 7u) / 8u;
    jpg.out_w = sideways ? jpg.h : jpg.w;
    jpg.out_h = sideways ? jpg.w : jpg.h;
    jpg.orient = info.orient;
    uint64_t bytes = (uint64_t)jpg.out_w * jpg.out_h * 3u;
    if (bytes > UINT32_MAX) return false;
    jpg.rgb = hb_os_alloc((uint32_t)bytes);
    if (!jpg.rgb) return false;
    int error = themer_jpg_decode(file, size, (int)n, icon_jpeg_row, &jpg);
    bool ok = error == THEMER_JPG_OK;
    if (ok) {
        uint32_t fit_w = width, fit_h = height;
        if ((uint64_t)jpg.out_w * height > (uint64_t)jpg.out_h * width)
            fit_h = (uint32_t)((uint64_t)jpg.out_h * width / jpg.out_w);
        else
            fit_w = (uint32_t)((uint64_t)jpg.out_w * height / jpg.out_h);
        if (!fit_w) fit_w = 1u;
        if (!fit_h) fit_h = 1u;
        uint32_t left = (width - fit_w) / 2u, top = (height - fit_h) / 2u;
        memset(rgba, 0, width * height * 4u);
        for (uint32_t y = 0; y < fit_h; ++y) {
            uint32_t sy = y * jpg.out_h / fit_h;
            for (uint32_t x = 0; x < fit_w; ++x) {
                uint32_t sx = x * jpg.out_w / fit_w;
                const uint8_t *s = jpg.rgb + ((size_t)sy * jpg.out_w + sx) * 3u;
                uint8_t *d = rgba + ((y + top) * width + x + left) * 4u;
                /* Icon cache pixels are B, G, R, A, matching decode_png(). */
                d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 0xffu;
            }
        }
    }
    hb_os_free(jpg.rgb);
    return ok;
}

/* An icon may be PNG or JPEG; the extension no longer decides the decoder. */
static bool load_image_path(const char *path, uint8_t *rgba,
                            uint32_t width, uint32_t height)
{
    uint32_t n = hb_fs_size(path);
    if (n < 4u || n > 8u * 1024u * 1024u) return false;
    uint8_t *file = hb_os_alloc(n);
    if (!file) return false;
    bool ok = false;
    if (hb_fs_read_chunked(path, file, n) == n) {
        if (n >= 33u && memcmp(file, "\x89PNG\r\n\x1a\n", 8u) == 0)
            ok = decode_png(file, n, rgba, width, height);
        else if (file[0] == 0xffu && file[1] == 0xd8u)
            ok = decode_jpg(file, n, rgba, width, height);
    }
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

/* These two make the thumbnail's 32-bit pixels at the start of the buffer that holds the source, which is never
 * behind the pixel being written */
static void bmh_to_thumb(uint8_t *work)
{
    const uint8_t *src = work + 32u;
    for (uint32_t y = 0; y < ICON_THUMB_SIZE; ++y) {
        uint32_t sy = y * 112u / ICON_THUMB_SIZE;
        for (uint32_t x = 0; x < ICON_THUMB_SIZE; ++x) {
            uint32_t sx = x * 112u / ICON_THUMB_SIZE;
            memcpy(work + (y * ICON_THUMB_SIZE + x) * 4u, src + (sy * 112u + sx) * 4u, 4u);
        }
    }
}

static bool native_thumb(uint32_t id, uint8_t *work)
{
    const uint32_t pixels = ICON_THUMB_SIZE * ICON_THUMB_SIZE;
    uint8_t *src = work + pixels;           /* RGB565 and alpha, at the end of the 32-bit pixels */
    char path[64];
    lv_snprintf(path, sizeof(path), PREVIEW_DIR "/icon-%08x.565a", (unsigned)id);
    if (hb_fs_read(path, src, pixels * 3u) != pixels * 3u) return false;
    for (uint32_t i = 0; i < pixels; ++i, src += 3) {
        uint16_t rgb = rd16(src);
        uint8_t alpha = src[2], *dst = work + i * 4u;
        dst[0] = (uint8_t)(((rgb & 31u) * 255u + 15u) / 31u);
        dst[1] = (uint8_t)((((rgb >> 5u) & 63u) * 255u + 31u) / 63u);
        dst[2] = (uint8_t)((((rgb >> 11u) & 31u) * 255u + 15u) / 31u);
        dst[3] = alpha;
    }
    return true;
}

/* work holds ICON_BYTES; the pixels are left at its start */
static bool item_thumb(int index, uint8_t *work)
{
    icon_item_t *item = &s_items[index];
    char path[ICON_PATH_SIZE];
    if (item->stage == 1u) return load_image_path(item->stage_path, work,
                                                 ICON_THUMB_SIZE, ICON_THUMB_SIZE);
    if (item->stage == 0u) {
        state_path(item, path);
        if (load_bmh(path, work)) { bmh_to_thumb(work); return true; }
    }
    if (item->native) return native_thumb(item->id, work);
    lv_snprintf(path, sizeof(path), APP_DIR "/%s/icon.bin", item->folder);
    if (!load_bmh(path, work)) return false;
    bmh_to_thumb(work);
    return true;
}

static void background_row(uint32_t y, uint32_t x, uint32_t count, uint32_t *out)
{
    const uint8_t *palette = s_space->wallpaper.bmh + 36u;
    const uint8_t *pixels = palette + 252u * 4u + y * SCREEN_W;
    const uint8_t *small = s_space->wallpaper.small + y / 4u * SMALL_WP_W * 4u;
    for (; count--; ++x) {
        uint32_t color = 0x555555u;
        if (s_space->wallpaper_kind == WALLPAPER_BMH) color = rd32(palette + pixels[x] * 4u);
        else if (s_space->wallpaper_kind == WALLPAPER_SMALL) color = rd32(small + x / 4u * 4u);
        *out++ = 0xff000000u | color;
    }
}

static void on_draw_background(lv_event_t *event)
{
    if (s_space) themer_draw_rows(event, background_row);
}

/* Use the same RGB565 format as Themer's working wallpaper thumbnails. The
 * app icons have transparent corners, so composite them onto the wallpaper
 * before packing to RGB565. This avoids the ARGB image path that rendered as
 * empty circles on the nano */
static bool render_icon_thumb(int index, int local, uint16_t *out, uint8_t *work)
{
    if (!work || !item_thumb(index, work)) return false;
    uint32_t image_x = 2u + (uint32_t)(local % 2) * 120u + (116u - ICON_THUMB_SIZE) / 2u;
    uint32_t image_y = 36u + (uint32_t)(local / 2) * 116u;
    for (uint32_t y = 0; y < ICON_THUMB_SIZE; ++y) {
        uint32_t behind[ICON_THUMB_SIZE];
        background_row(image_y + y, image_x, ICON_THUMB_SIZE, behind);
        for (uint32_t x = 0; x < ICON_THUMB_SIZE; ++x) {
            const uint8_t *src = work + (y * ICON_THUMB_SIZE + x) * 4u;
            const uint8_t *bg = (const uint8_t *)&behind[x];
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

/* What Home shows behind the icons: the applied wallpaper or the stock one chosen in Settings */
static void load_background(void)
{
    uint8_t *bmh = s_space->wallpaper.bmh;
    if (hb_fs_size(WALLPAPER_FILE) == BMH_WP_BYTES &&
        hb_fs_read_chunked(WALLPAPER_FILE, bmh, BMH_WP_BYTES) == BMH_WP_BYTES &&
        rd16(bmh) == 0x0064u && rd32(bmh + 16u) == SCREEN_H &&
        rd32(bmh + 20u) == SCREEN_W && rd32(bmh + 32u) == 252u) {
        s_space->wallpaper_kind = WALLPAPER_BMH;
        return;
    }
    uint32_t color = (uint32_t)hb_devcolor_get();
    if (color > 11u) color = 0u;
    int choice = -1;
    char *xml = (char *)bmh;                /* no wallpaper is in there yet */
    uint32_t n = hb_fs_read("/iPod_Control/Device/iPodSettings.xml", xml, 4095u);
    static const char tag[] = "<Wallpaper>";
    for (uint32_t j = 0; j + sizeof(tag) - 1u < n; ++j) {
        if (memcmp(xml + j, tag, sizeof(tag) - 1u) != 0) continue;
        char digit = xml[j + sizeof(tag) - 1u];
        if (digit >= '0' && digit <= '9') choice = digit - '0';
        break;
    }
    uint32_t id;
    if (choice >= 0 && choice <= 3) {
        const uint32_t base[] = {WP_COLOR_BASE_ID, WP_STRIPES_BASE_ID,
                                 WP_DOTS_BASE_ID, WP_RIPPLES_BASE_ID};
        id = base[choice] + color;
    } else {
        id = color == 1u ? WP_2012_GRAY_ID : WP_2012_BLACK_ID;
    }
    char path[64];
    lv_snprintf(path, sizeof(path), PREVIEW_DIR "/wallpaper-%08x.png", (unsigned)id);
    s_space->wallpaper_kind = load_image_path(path, s_space->wallpaper.small, SMALL_WP_W, SMALL_WP_H) ?
        WALLPAPER_SMALL : WALLPAPER_NONE;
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

static bool build_bmh_from_image(const char *path, uint32_t id, uint8_t *bmh)
{
    if (!load_image_path(path, bmh + 32u, 112u, 112u)) return false;
    if (hb_fs_read(THEMER_ICON_FILE, bmh, 32u) != 32u ||
        rd32(bmh + 16u) != 112u || rd32(bmh + 20u) != 112u ||
        rd32(bmh + 28u) != ICON_BYTES - 32u) return false;
    wr32(bmh + 24u, id);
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
    if (needs_png && !bmh) return false;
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
            if (!build_bmh_from_image(item->stage_path, item->id, bmh) ||
                !hb_fs_write(saved, bmh, ICON_BYTES) || !install_live_bmh(i, bmh)) {
                ok = false; break;
            }
        }
        item->stage = 0u;
        item->stage_path[0] = '\0';
    }
    if (bmh) hb_os_free(bmh);
    if (ok) hb_silver_home_reload();
    return ok;
}

static void set_notice(const char *message)
{
    lv_strlcpy(s_notice, message, sizeof(s_notice));
    if (s_message) lv_label_set_text(s_message, s_notice);
}

static void show_icon_preview(void);
static void show_icon_picker(void);
static void show_batch_picker(void);

static void on_cancel(lv_event_t *event)
{
    (void)event;
    prefetch_cancel();
    s_prefetch_page = -1;
    s_space = NULL;         /* Home frees the block */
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
    int page = (int)(intptr_t)lv_event_get_user_data(event);
    if (page < 0) page = 0;
    int pages = (s_item_count + ICON_PAGE_SIZE - 1) / ICON_PAGE_SIZE;
    if (page >= pages) page = pages - 1;
    if (page == s_page) return;
    s_transition_direction = page > s_page ? -1 : 1;
    s_page = page;
    show_icon_preview();
}

static void on_page_swipe(lv_event_t *event)
{
    /* The handler stays on the screen object after the icon screens are closed */
    if (!s_space || s_visibility_mode || lv_event_get_code(event) != LV_EVENT_GESTURE) return;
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

static lv_obj_t *header(lv_obj_t *screen, const char *title, void (*back)(lv_event_t *))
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
    return name;
}

static void add_background(void)
{
    lv_obj_t *image = lv_image_create(s_screen);
    lv_obj_set_pos(image, 0, 0); lv_obj_set_size(image, SCREEN_W, SCREEN_H);
    lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(image, on_draw_background, LV_EVENT_DRAW_MAIN, NULL);
}

static void add_tile(lv_obj_t *parent, int index, int local, uint8_t *work)
{
    int col_n = local % 2, row = local / 2;
    lv_obj_t *tile = lv_obj_create(parent);
    int target_x = 2 + col_n * 120;
    lv_obj_set_size(tile, 116, 116);
    lv_obj_set_pos(tile, target_x, 36 + row * 116);
    lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(tile, 0, 0); lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_set_style_shadow_width(tile, 0, 0);
    lv_obj_set_style_shadow_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(tile, on_tile, LV_EVENT_CLICKED, (void *)(intptr_t)index);

    memset(&s_thumb_dsc[local], 0, sizeof(s_thumb_dsc[local]));
    s_thumb_dsc[local].header.magic = LV_IMAGE_HEADER_MAGIC;
    s_thumb_dsc[local].header.cf = LV_COLOR_FORMAT_RGB565;
    s_thumb_dsc[local].header.w = ICON_THUMB_SIZE;
    s_thumb_dsc[local].header.h = ICON_THUMB_SIZE;
    s_thumb_dsc[local].header.stride = ICON_THUMB_SIZE * 2u;
    s_thumb_dsc[local].data_size = sizeof(s_thumb[local]);
    if (!s_show_prefetched &&
        !render_icon_thumb(index, local, s_thumb[local], work))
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
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_label_set_max_lines(label, 2);
    lv_obj_set_size(label, 114, ICON_LABEL_HEIGHT);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    /* Keep the title below the full image canvas so it cannot cover any of
       the icon artwork */
    lv_obj_set_pos(label, 1, ICON_THUMB_SIZE);
    lv_obj_add_flag(label, LV_OBJ_FLAG_GESTURE_BUBBLE);
}

static void prefetch_render(int page)
{
    uint8_t *work = hb_os_alloc(ICON_BYTES);
    if (!work) return;
    int start = page * ICON_PAGE_SIZE;
    for (int local = 0; local < ICON_PAGE_SIZE; ++local) {
        int index = start + local;
        if (index < s_item_count) {
            if (!render_icon_thumb(index, local, s_space->prefetch[local], work))
                memset(s_space->prefetch[local], 0, sizeof(s_space->prefetch[local]));
        } else {
            memset(s_space->prefetch[local], 0, sizeof(s_space->prefetch[local]));
        }
    }
    hb_os_free(work);
}

static void prefetch_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    s_prefetch_timer = NULL;
    if (!s_space || s_visibility_mode || s_prefetch_wanted < 0) return;
    int page = s_prefetch_wanted;
    s_prefetch_wanted = -1;
    prefetch_render(page);
    s_prefetch_page = page;
}

static void prefetch_cancel(void)
{
    if (s_prefetch_timer) lv_timer_delete(s_prefetch_timer);
    s_prefetch_timer = NULL;
}

static void show_icon_preview(void)
{
    int transition = s_transition_direction;
    bool prefetched = transition && s_prefetch_page == s_page;
    prefetch_cancel();
    if (!transition) s_prefetch_page = -1;
    if (prefetched) {
        memcpy(s_thumb, s_space->prefetch, sizeof(s_thumb));
        s_prefetch_page = -1;
    }
    s_show_prefetched = prefetched;
    lv_obj_clean(s_screen); s_message = NULL; s_apply_button = NULL;
    lv_obj_set_style_bg_color(s_screen, col(0x202020), 0);
    add_background();
    /* Both pages are drawn by one sheet.  A swipe slides the whole sheet
     * from the screen edge instead of nudging each tile by 24 pixels. */
    lv_obj_t *sheet = lv_obj_create(s_screen);
    lv_obj_set_size(sheet, SCREEN_W, SCREEN_H);
    lv_obj_set_pos(sheet, -s_transition_direction * (int32_t)SCREEN_W, 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(sheet, 0, 0);
    lv_obj_set_style_pad_all(sheet, 0, 0);
    lv_obj_set_style_radius(sheet, 0, 0);
    lv_obj_set_style_shadow_width(sheet, 0, 0);
    lv_obj_clear_flag(sheet, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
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
    uint8_t *work = hb_os_alloc(ICON_BYTES);
    for (int i = start; i < end; ++i) add_tile(sheet, i, i - start, work);
    hb_os_free(work);
    s_show_prefetched = false;
    if (transition) {
        lv_anim_t animation;
        lv_anim_init(&animation);
        lv_anim_set_var(&animation, sheet);
        lv_anim_set_values(&animation, -transition * (int32_t)SCREEN_W, 0);
        lv_anim_set_time(&animation, 180);
        lv_anim_set_exec_cb(&animation, animate_tile_x);
        lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
        lv_anim_start(&animation);
    }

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
    if (s_item_count > ICON_PAGE_SIZE) {
        int wanted = s_page + (transition > 0 ? -1 : 1);
        if (wanted < 0 || wanted >= pages) wanted = s_page + (transition > 0 ? 1 : -1);
        if (wanted >= 0 && wanted < pages && wanted != s_page) {
            s_prefetch_wanted = wanted;
            s_prefetch_timer = lv_timer_create(prefetch_timer_cb, 220, NULL);
            if (s_prefetch_timer) lv_timer_set_repeat_count(s_prefetch_timer, 1);
        }
    }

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
    memset(s_space->picker_thumb_ready, 0, sizeof(s_space->picker_thumb_ready));
    hb_dir_t dir; char name[PICKER_NAME_SIZE]; bool is_dir = false;
    char path[192]; picker_dir_path(path);
    if (!hb_fs_dir_open(&dir, path, false)) return;
    while (s_picker_count < PICKER_ITEMS_MAX &&
           hb_fs_dir_next(&dir, name, sizeof(name), &is_dir)) {
        if (name[0] == '.' || (s_batch_picker && !is_dir) || (!is_dir && !ends_image(name))) continue;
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
    size_t n = image_stem_length(filename);
    if (!n) return false;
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
    return s_picker_thumbs[slot];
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
        if (is_dir || !ends_image(name)) continue;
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
    uint8_t *rgba = hb_os_alloc(PICKER_THUMB_SIZE * PICKER_THUMB_SIZE * 4u);
    int end = first + (int)PICKER_THUMB_SLOTS;
    if (end > s_picker_count) end = s_picker_count;
    for (int i = first; i < end; ++i) {
        if (s_picker_is_folder[i] || s_space->picker_thumb_ready[i]) continue;
        s_space->picker_thumb_ready[i] = 1;
        lv_snprintf(full, sizeof(full), "%s/%s", directory, s_picker_names[i]);
        uint16_t *thumb = picker_thumb_pixels((uint32_t)i);
        if (!rgba || !load_image_path(full, rgba, PICKER_THUMB_SIZE,
                                      PICKER_THUMB_SIZE)) {
            for (uint32_t p = 0; p < PICKER_THUMB_SIZE * PICKER_THUMB_SIZE; ++p)
                thumb[p] = 0xffffu;
        } else {
            for (uint32_t p = 0; p < PICKER_THUMB_SIZE * PICKER_THUMB_SIZE; ++p) {
                const uint8_t *src = rgba + p * 4u;
                uint32_t a = src[3];
                /* load_image_path returns the icon cache's B,G,R,A order. */
                uint32_t b = (src[0] * a + 255u * (255u - a) + 127u) / 255u;
                uint32_t g = (src[1] * a + 255u * (255u - a) + 127u) / 255u;
                uint32_t r = (src[2] * a + 255u * (255u - a) + 127u) / 255u;
                thumb[p] = (uint16_t)(((r >> 3u) << 11u) |
                                      ((g >> 2u) << 5u) | (b >> 3u));
            }
        }
        lv_obj_t *row = lv_obj_get_child(list, i);
        if (row) lv_obj_invalidate(row);
    }
    hb_os_free(rgba);
}

static void picker_scroll_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_SCROLL)
        refresh_picker_thumbs(lv_event_get_target(event));
}

static void show_icon_picker(void)
{
    prefetch_cancel();
    s_prefetch_page = -1;
    s_prefetch_wanted = -1;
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
    for (uint32_t i = 0; i < (uint32_t)s_picker_count; ++i) {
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
    lv_obj_add_event_cb(list, picker_scroll_cb, LV_EVENT_SCROLL, NULL);
    if (!s_picker_count) {
        lv_obj_t *empty = text(list, s_batch_picker ? "No icon folders found" : "No icon images found",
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
            lv_image_set_src(image, &s_picker_thumb_dsc[i]);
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
    refresh_picker_thumbs(list);
}

static void show_batch_picker(void)
{
    s_notice[0] = '\0'; s_batch_picker = true; s_picker_folder[0] = '\0';
    scan_picker(); show_icon_picker();
}

static visibility_space_t *visibility(void)
{
    return &s_space->thumbs.visibility;
}

static bool visibility_hidden(const char *id)
{
    visibility_space_t *v = visibility();
    uint32_t at = 0, length = (uint32_t)strlen(id);
    while (at < v->hidden_len) {
        uint32_t end = at;
        while (end < v->hidden_len && v->hidden_text[end] != '|' &&
               v->hidden_text[end] != '\n' && v->hidden_text[end] != '\r') ++end;
        if (end - at == length && memcmp(v->hidden_text + at, id, length) == 0) return true;
        while (end < v->hidden_len && v->hidden_text[end] != '\n') ++end;
        while (end < v->hidden_len && (v->hidden_text[end] == '\n' || v->hidden_text[end] == '\r')) ++end;
        at = end;
    }
    return false;
}

static void visibility_load(void)
{
    visibility_space_t *v = visibility();
    uint32_t n = hb_fs_size(HIDDEN_APP_FILE);
    if (n > HIDDEN_TEXT_MAX) n = 0;
    if (n && hb_fs_read(HIDDEN_APP_FILE, v->hidden_text, n) != n) n = 0;
    v->hidden_len = n;
    v->hidden_text[n] = '\0';
}

static bool visibility_commit(void)
{
    visibility_space_t *v = visibility();
    v->hidden_text[v->hidden_len] = '\0';
    if (!v->hidden_len) return !hb_fs_exists(HIDDEN_APP_FILE) || hb_fs_remove(HIDDEN_APP_FILE);
    return hb_fs_write(HIDDEN_APP_FILE, v->hidden_text, v->hidden_len);
}

static bool visibility_add(const char *id, const char *name)
{
    visibility_space_t *v = visibility();
    uint32_t id_n = (uint32_t)strlen(id), name_n = (uint32_t)strlen(name);
    if (visibility_hidden(id)) return true;
    if (v->hidden_len + id_n + name_n + 2u > HIDDEN_TEXT_MAX) return false;
    char *p = v->hidden_text + v->hidden_len;
    memcpy(p, id, id_n); p += id_n; *p++ = '|';
    memcpy(p, name, name_n); p += name_n; *p++ = '\n';
    v->hidden_len = (uint32_t)(p - v->hidden_text);
    *p = '\0';
    return true;
}

static void visibility_remove(const char *id)
{
    visibility_space_t *v = visibility();
    uint32_t length = (uint32_t)strlen(id), at = 0, keep = 0;
    while (at < v->hidden_len) {
        uint32_t end = at, id_end = at;
        while (end < v->hidden_len && v->hidden_text[end] != '\n') ++end;
        while (id_end < end && v->hidden_text[id_end] != '|') ++id_end;
        if (id_end - at != length || memcmp(v->hidden_text + at, id, length) != 0) {
            uint32_t line = end - at;
            if (line && v->hidden_text[at + line - 1u] == '\r') --line;
            if (keep != at) memmove(v->hidden_text + keep, v->hidden_text + at, line);
            keep += line;
            if (end < v->hidden_len) v->hidden_text[keep++] = '\n';
        }
        at = end < v->hidden_len ? end + 1u : end;
    }
    v->hidden_len = keep;
    v->hidden_text[keep] = '\0';
}

static void visibility_add_item(const char *id, const char *name, bool hidden)
{
    visibility_space_t *v = visibility();
    if (!id[0] || name_equal(id, "hb.themer") || v->count >= VISIBILITY_MAX) return;
    for (uint32_t i = 0; i < v->count; ++i)
        if (name_equal(v->items[i].sbid, id)) return;
    app_visibility_t *item = &v->items[v->count++];
    memset(item, 0, sizeof(*item));
    lv_strlcpy(item->sbid, id, sizeof(item->sbid));
    lv_strlcpy(item->name, name[0] ? name : id, sizeof(item->name));
    item->hidden = hidden ? 1u : 0u;
}

static void visibility_collect(void)
{
    visibility_space_t *v = visibility();
    uint32_t at = 0;
    while (at < v->hidden_len) {
        uint32_t end = at, bar = at;
        while (end < v->hidden_len && v->hidden_text[end] != '\n') ++end;
        while (bar < end && v->hidden_text[bar] != '|') ++bar;
        uint32_t id_n = bar - at;
        if (id_n && id_n < 24u) {
            char id[24], name[65];
            uint32_t name_at = bar < end ? bar + 1u : bar, name_n = end - name_at;
            if (name_n && v->hidden_text[name_at + name_n - 1u] == '\r') --name_n;
            if (id_n >= sizeof(id) || name_n > 64u) { at = end + 1u; continue; }
            memcpy(id, v->hidden_text + at, id_n); id[id_n] = '\0';
            memcpy(name, v->hidden_text + name_at, name_n); name[name_n] = '\0';
            if (!name_equal(id, "hb.themer"))
                visibility_add_item(id, name, true);
        }
        at = end < v->hidden_len ? end + 1u : end;
    }
}

static void show_visibility_screen(void);

static void on_visibility_toggle(lv_event_t *event)
{
    int index = (int)(intptr_t)lv_event_get_user_data(event);
    visibility_space_t *v = visibility();
    if (index < 0 || index >= (int)v->count) return;
    app_visibility_t *item = &v->items[index];
    bool ok;
    if (item->hidden) {
        visibility_remove(item->sbid);
        ok = visibility_commit();
        if (ok) {
            item->hidden = 0u;
            hb_silver_home_show_item(item->sbid);
            hb_silver_home_reload();
        }
    } else {
        ok = visibility_add(item->sbid, item->name) && visibility_commit();
        if (ok) {
            item->hidden = 1u;
            hb_silver_home_hide_item(item->sbid);
            hb_silver_home_reload();
        }
    }
    if (!ok) lv_strlcpy(s_notice, "Could not save hidden apps", sizeof(s_notice));
    show_visibility_screen();
}

static void on_visibility_show_all(lv_event_t *event)
{
    (void)event;
    visibility_space_t *v = visibility();
    for (uint32_t i = 0; i < v->count; ++i)
        if (v->items[i].hidden) visibility_remove(v->items[i].sbid);
    bool ok = visibility_commit();
    if (ok) {
        for (uint32_t i = 0; i < v->count; ++i) {
            if (!v->items[i].hidden) continue;
            v->items[i].hidden = 0u;
            hb_silver_home_show_item(v->items[i].sbid);
        }
        hb_silver_home_reload();
    }
    if (!ok) lv_strlcpy(s_notice, "Could not save hidden apps", sizeof(s_notice));
    show_visibility_screen();
}

static void on_visibility_back(lv_event_t *event)
{
    (void)event;
    s_visibility_mode = false;
    s_space = NULL;
    if (s_return_home) s_return_home();
}

static void show_visibility_screen(void)
{
    visibility_space_t *v = visibility();
    lv_obj_clean(s_screen); s_message = NULL; s_apply_button = NULL;
    lv_obj_set_style_bg_color(s_screen, col(0xf2f2f7), 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    lv_obj_t *title = header(s_screen, "Hide Apps", on_visibility_back);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(title, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *hint = text(s_screen, s_notice[0] ? s_notice : "Tap an app to hide or show it.",
                          0x636366, &lv_font_montserrat_12);
    lv_obj_set_width(hint, 232);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 51);

    lv_obj_t *show_all = lv_button_create(s_screen);
    lv_obj_set_size(show_all, 224, 38);
    lv_obj_align(show_all, LV_ALIGN_TOP_MID, 0, 70);
    button_style(show_all, false);
    lv_obj_add_event_cb(show_all, on_visibility_show_all, LV_EVENT_CLICKED, NULL);
    lv_obj_t *show_label = text(show_all, "Show All Hidden Apps", 0x007aff,
                                &lv_font_montserrat_14);
    lv_obj_center(show_label);

    lv_obj_t *list = lv_obj_create(s_screen);
    lv_obj_set_size(list, 240, 312);
    lv_obj_set_pos(list, 0, 112);
    lv_obj_set_style_bg_color(list, col(0xf2f2f7), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 1, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    if (!v->count) {
        lv_obj_t *empty = text(list, "No installed apps found", 0x8e8e93,
                               &lv_font_montserrat_16);
        lv_obj_align(empty, LV_ALIGN_TOP_MID, 0, 32);
        return;
    }
    int32_t row_y = 0;
    for (uint32_t i = 0; i < v->count; ++i) {
        lv_obj_t *row = lv_button_create(list);
        lv_point_t text_size;
        lv_text_get_size(&text_size, v->items[i].name, &lv_font_montserrat_16,
                         0, 0, 164, LV_TEXT_FLAG_BREAK_ALL);
        int32_t name_h = text_size.y < 18 ? 18 : text_size.y;
        if (name_h > 36) name_h = 36;
        int32_t row_h = name_h + 30;
        lv_obj_set_size(row, 240, row_h);
        lv_obj_set_pos(row, 0, row_y);
        row_y += row_h + 1;
        lv_obj_set_style_radius(row, 0, 0);
        lv_obj_set_style_bg_color(row, col(v->items[i].hidden ? 0xe5e5ea : 0xffffff), 0);
        lv_obj_set_style_bg_color(row, col(0xd1d1d6), LV_STATE_PRESSED);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_add_event_cb(row, on_visibility_toggle, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *name = text(row, v->items[i].name,
                              v->items[i].hidden ? 0x8e8e93 : 0x1c1c1e,
                              &lv_font_montserrat_16);
        lv_label_set_long_mode(name, LV_LABEL_LONG_WRAP);
        lv_label_set_max_lines(name, 2);
        lv_obj_set_size(name, 164, name_h);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 12, 0);
        lv_obj_t *sw = lv_switch_create(row);
        lv_obj_set_size(sw, 44, 26);
        lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -12, 0);
        lv_obj_clear_flag(sw, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(sw, col(0xE5E5EA), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(sw, LV_OPA_TRANSP, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(sw, col(0x34c759), LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(sw, col(0xffffff), LV_PART_KNOB);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_KNOB);
        lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_KNOB);
        lv_obj_set_style_pad_all(sw, -4, LV_PART_KNOB);
        lv_obj_set_style_shadow_width(sw, 2, LV_PART_KNOB);
        lv_obj_set_style_shadow_opa(sw, LV_OPA_20, LV_PART_KNOB);
        if (!v->items[i].hidden) lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
}

bool themer_visibility_open(lv_obj_t *screen, void (*return_home)(void))
{
    icon_space_t *space = screen ? (icon_space_t *)themer_block_resize(sizeof(*space), 0) : NULL;
    if (!space) return false;
    prefetch_cancel();
    s_prefetch_page = -1; s_prefetch_wanted = -1;
    s_space = space;
    s_screen = screen; s_return_home = return_home; s_visibility_mode = true;
    s_notice[0] = '\0'; s_batch_picker = false;
    visibility_load();
    scan_apps();
    visibility_collect();
    show_visibility_screen();
    return true;
}

/* False when there is not enough memory; the screen is untouched then */
bool themer_icons_open(lv_obj_t *screen, void (*return_home)(void))
{
    icon_space_t *space = screen ? (icon_space_t *)themer_block_resize(sizeof(*space), 0) : NULL;
    if (!space) return false;
    prefetch_cancel();
    s_prefetch_page = -1; s_prefetch_wanted = -1;
    s_space = space;
    s_screen = screen; s_return_home = return_home; s_page = 0;
    s_visibility_mode = false;
    if (s_gesture_screen != screen) {
        lv_obj_add_event_cb(s_screen, on_page_swipe, LV_EVENT_GESTURE, NULL);
        s_gesture_screen = screen;
    }
    scan_apps();
    load_background();
    s_picker_item = -1;
    show_icon_preview();
    return true;
}

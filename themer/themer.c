/* Themer
 * Version 6
 *
 * Custom themes for iPod nano
 *
 * Created by ZanuZoss
 * https://zanuzoss.website/ */

#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_touch_mb.h"
#include "hb_sysfx.h"
#include "lvgl/lvgl.h"
#include "themer_memory.h"
#include "themer_png.h"
#include "themer_jpg.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

extern const lv_image_dsc_t themer_zanuzoss_icon;
extern const lv_image_dsc_t themer_zanuzoss_text;
extern const lv_font_t lv_font_montserrat_12;
extern void themer_v4_ensure_resident(void);
extern bool themer_icons_open(lv_obj_t *screen, void (*return_home)(void));
extern bool themer_visibility_open(lv_obj_t *screen, void (*return_home)(void));

#define WALLPAPER_DIR       "/Data/Themer/Wallpapers"
#define SETTINGS_DIR        "/Data/Themer/Settings"
#define SELECTION_FILE      SETTINGS_DIR "/selection.txt"
#define FOLDER_FILE         SETTINGS_DIR "/folder.txt"
#define FIT_FILE            SETTINGS_DIR "/fit.txt"
#define PERSISTED_BMH_FILE  "/Data/Themer/applied.bmh"
#define CREDITS_FILE        "/Apps/Themer.nanoapp/credits.txt"
#define CREDITS_MAX         4096u
#define DEFAULT_DEVCOLOR_FILE SETTINGS_DIR "/device_default_color.txt"
#define DEVCOLOR_FILE       "/Library/devcolor"
#define MAX_WALLPAPERS      32
#define NAME_CAPACITY       96
#define FOLDER_PATH_CAPACITY 128
#define WALLPAPER_PATH_CAPACITY 280
#define MAX_IMAGE_FILE_BYTES (8u * 1024u * 1024u)
#define BMP_PIECE_BYTES     16384u
#define MAX_SOURCE_PIXELS   (16u * 1024u * 1024u)
#define SCREEN_W            240u
#define SCREEN_H            432u
#define SOURCE_CANVAS_W     768u /* 16:9 at screen height for horizontal crop/pan */
#define SOURCE_CANVAS_H     SCREEN_H
#define PIXEL_COUNT         (SCREEN_W * SCREEN_H)
#define THUMB_W             42u
#define THUMB_H             58u
#define THUMB_BYTES         (THUMB_W * THUMB_H * 2u)

/* Nano 7 1.1.2 bitmap cache, discovered on a 2012 nano */
#define BMC_THIS            0x089a78d0u
#define WP_FIRST_ID         0x0dad0151u
#define MAX_WALLPAPER_TARGETS 5u
#define BMC_ENTRY_WORDS     6u
#define BMC_PINNED_REF      0x00010000u

/* Dithered 252-color palette in native SilverDB BMH format 0x0064 */
#define BMH_HEADER_BYTES    32u
#define BMH_PALETTE_COUNT   252u /* 6 red x 7 green x 6 blue; <= SilverDB's 255 cap */
#define BMH_PALETTE_BYTES   (4u + BMH_PALETTE_COUNT * 4u)
#define BMH_PIXEL_BYTES     PIXEL_COUNT
#define BMH_TOTAL_BYTES     (BMH_HEADER_BYTES + BMH_PALETTE_BYTES + BMH_PIXEL_BYTES)
#define BMH_ALLOC_BYTES     (BMH_TOTAL_BYTES + 24u)
#define THEMER_BUFFER_MAGIC_V1 0x54484d52u /* THMR: prior V5 trailer */
#define THEMER_BUFFER_MAGIC 0x324d4854u /* THM2: original cache row saved */

typedef struct {
    uint32_t id;
    uint32_t stock_offset;
} themer_wallpaper_target_t;

/* Resource IDs verified against the full size 240x432 artwork in
 * ~/Desktop/allipodswallpapers. Each family has one image per color, in the
 * same order as hb_devcolor_get(): solid, stripes, dots, and rings. The
 * 117x200 files are picker previews and are not wallpaper targets */
#define WP_COLOR_BASE_ID   0x0dad02a7u
#define WP_STRIPES_BASE_ID 0x0dad02c1u
#define WP_DOTS_BASE_ID    0x0dad02dbu
#define WP_RIPPLES_BASE_ID 0x0dad02f5u
#define WP_2012_BLACK_ID   0x0dad030fu
#define WP_2012_GRAY_ID    0x0dad0310u
#define WP_2012_BLACK_OFFSET 0x00a9b80cu
#define WP_2012_GRAY_OFFSET  0x00ab4d34u
static themer_wallpaper_target_t s_wallpaper_targets[MAX_WALLPAPER_TARGETS];
static uint32_t s_wallpaper_target_count;
/* Cache buffers from the previous color can be repurposed for the new color's
 * four color specific wallpaper slots. This keeps color changes from growing
 * pinned OS heap usage by roughly 1.6 MB each time */
static uint8_t *s_retarget_reuse_pool[64];
static uint32_t s_retarget_reuse_count;
static int s_settings_wallpaper = -1;

static const char *const s_device_color_names[] = {
    "Slate", "Silver", "Blue", "Green", "Yellow", "Pink",
    "Purple", "Product (RED)", "Space Gray (2015)", "Gold (2015)", "Pink (2015)",
    "Blue (2015)"
};
/* Rainbow order, followed by the neutral finishes. These remain NanoApps'
 * original device color indices when selected */
static const uint8_t s_device_color_order[] = {
    7, 9, 4, 3, 2, 11, 6, 5, 10, 0, 8, 1
};
static const uint32_t s_device_color_rgb[] = {
    0x6e7277u, 0x9aa5b1u, 0x1e88e5u, 0x43a047u, 0xf6be00u, 0xec407au,
    0x8e24aau, 0xe53935u, 0x546e7au, 0xd4a017u, 0xec407au, 0x1e88e5u
};
#define DEVICE_COLOR_COUNT ((int)(sizeof(s_device_color_names) / sizeof(s_device_color_names[0])))

static int s_default_device_color = -1;
static bool ensure_default_device_color(void);

static int read_settings_wallpaper(void)
{
    char xml[4096];
    uint32_t n = hb_fs_read("/iPod_Control/Device/iPodSettings.xml", xml,
                            sizeof(xml) - 1u);
    if (n == 0 || n >= sizeof(xml)) return -1;
    xml[n] = '\0';
    static const char open[] = "<Wallpaper>";
    const char close[] = "</Wallpaper>";
    char *value = 0;
    for (uint32_t pos = 0; pos + sizeof(open) - 1u <= n; ++pos) {
        uint32_t i = 0;
        while (i < sizeof(open) - 1u && xml[pos + i] == open[i]) ++i;
        if (i == sizeof(open) - 1u) { value = xml + pos + i; break; }
    }
    if (!value) return -1;
    if (*value < '0' || *value > '9') return -1;
    int result = 0;
    while (*value >= '0' && *value <= '9') {
        result = result * 10 + (*value++ - '0');
        if (result > 255) return -1;
    }
    if (strncmp(value, close, sizeof(close) - 1u) != 0) return -1;
    return result;
}

static bool select_wallpaper_targets(void)
{
    if (s_default_device_color < 0 && !ensure_default_device_color()) return false;
    s_settings_wallpaper = read_settings_wallpaper();
    int current_color = hb_devcolor_get();
    if (current_color < 0 || current_color >= DEVICE_COLOR_COUNT)
        current_color = s_default_device_color;
    if (current_color < 0 || current_color >= DEVICE_COLOR_COUNT) return false;
    uint32_t color = (uint32_t)current_color;
    s_wallpaper_target_count = 0;
    const uint32_t bases[] = {
        WP_COLOR_BASE_ID, WP_STRIPES_BASE_ID, WP_DOTS_BASE_ID, WP_RIPPLES_BASE_ID
    };
    for (uint32_t i = 0; i < sizeof(bases) / sizeof(bases[0]); ++i) {
        s_wallpaper_targets[s_wallpaper_target_count].id = bases[i] + color;
        s_wallpaper_targets[s_wallpaper_target_count].stock_offset = 0;
        ++s_wallpaper_target_count;
    }
    if (color == 1u) {
        s_wallpaper_targets[s_wallpaper_target_count++] =
            (themer_wallpaper_target_t){WP_2012_GRAY_ID, WP_2012_GRAY_OFFSET};
    } else {
        s_wallpaper_targets[s_wallpaper_target_count++] =
            (themer_wallpaper_target_t){WP_2012_BLACK_ID, WP_2012_BLACK_OFFSET};
    }
    return s_wallpaper_target_count != 0u;
}

static bool ensure_default_device_color(void)
{
    char saved[4] = {0};
    uint32_t n = hb_fs_read(DEFAULT_DEVCOLOR_FILE, saved, sizeof(saved) - 1u);
    int value = -1;
    if (n > 0) {
        for (uint32_t i = 0; i < n && saved[i] >= '0' && saved[i] <= '9'; ++i)
            value = value < 0 ? saved[i] - '0' : value * 10 + saved[i] - '0';
    }
    if (value >= 0 && value < DEVICE_COLOR_COUNT) {
        s_default_device_color = value;
        return true;
    }

    /* Capture the device's native color once, before Themer changes it */
    value = hb_devcolor_get();
    if (value < 0 || value >= DEVICE_COLOR_COUNT) return false;
    char text[3];
    uint32_t len;
    if (value >= 10) {
        text[0] = (char)('0' + value / 10);
        text[1] = (char)('0' + value % 10);
        len = 2;
    } else {
        text[0] = (char)('0' + value);
        len = 1;
    }
    if (!hb_fs_write(DEFAULT_DEVCOLOR_FILE, text, len)) return false;
    s_default_device_color = value;
    return true;
}

static char s_names[MAX_WALLPAPERS][NAME_CAPACITY];
static bool s_is_folder[MAX_WALLPAPERS];
static int s_count;
static int s_selected;
static char s_folder_path[FOLDER_PATH_CAPACITY];
/* The wallpaper screens' block (themer_memory.h): a thumbnail for each list entry, followed by the opened picture
 * while the preview shows it. NULL thumbnails mean there was no memory for them */
static uint8_t *s_thumb_pixels;
static uint32_t s_thumb_bytes;
/* The picture at screen height, as rows of B, G, R. A canvas for a thumbnail has only the rows it samples */
static uint8_t *s_canvas;
static bool s_canvas_is_thumb;
static uint32_t s_source_w = SCREEN_W, s_source_h = SCREEN_H;
static lv_image_dsc_t s_thumb_dsc[MAX_WALLPAPERS];
static bool s_thumb_ready[MAX_WALLPAPERS];
static bool s_preview_ready;
static uint32_t s_zoom = 256u;
static int32_t s_pan_x, s_pan_y;
static int32_t s_touch_x, s_touch_y;
static uint32_t s_pinch_start_zoom = 256u;
static uint32_t s_pinch_start_distance = 1u;
static bool s_pinch_active;
static bool s_drag_active;

static bool s_in_preview;
static uint32_t s_mem_free, s_mem_largest, s_mem_need, s_mem_largest_need;
static uint32_t s_png_width, s_png_height;
static bool s_png_idat_joined;
static uint32_t s_png_reject_reason;
static uint32_t s_png_decode_error;
static lv_obj_t *s_gesture_label;
static uint32_t s_readout_zoom;
static int s_readout_fingers = -1;
static uint32_t s_rendered_zoom;
static int32_t s_rendered_pan_x, s_rendered_pan_y;
static lv_obj_t *s_image;
static lv_obj_t *s_message;
static lv_obj_t *s_root_screen;
static lv_obj_t *s_apply_button;
static char s_notice[112];

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool ascii_equal_fold(char a, char b)
{
    if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
    if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
    return a == b;
}

static bool ascii_ends_with(const char *name, const char *suffix)
{
    size_t n = strlen(name);
    size_t m = strlen(suffix);
    if (n < m) return false;
    for (size_t i = 0; i < m; ++i)
        if (!ascii_equal_fold(name[n - m + i], suffix[i])) return false;
    return true;
}

static bool is_wallpaper_name(const char *name)
{
    return ascii_ends_with(name, ".bmp") || ascii_ends_with(name, ".png") ||
           ascii_ends_with(name, ".jpg") || ascii_ends_with(name, ".jpeg");
}

static int compare_names_folded(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
        if (ca < cb) return -1;
        if (ca > cb) return 1;
    }
    if (*a) return 1;
    if (*b) return -1;
    return 0;
}

static void migrate_state_file(const char *old_path, const char *new_path)
{
    if (hb_fs_exists(new_path) || !hb_fs_exists(old_path)) return;
    uint32_t size = hb_fs_size(old_path);
    if (size == 0 || size > 512u) return;
    uint8_t bytes[512];
    if (hb_fs_read(old_path, bytes, size) != size) return;
    if (hb_fs_write(new_path, bytes, size)) (void)hb_fs_remove(old_path);
}

static void migrate_settings_files(void)
{
    hb_fs_mkdir("/Data/Themer");
    hb_fs_mkdir(SETTINGS_DIR);
    migrate_state_file("/Data/Themer/selection.txt", SELECTION_FILE);
    migrate_state_file("/Data/Themer/folder.txt", FOLDER_FILE);
    migrate_state_file("/Data/Themer/fit.txt", FIT_FILE);
    migrate_state_file("/Data/Themer/device_default_color.txt", DEFAULT_DEVCOLOR_FILE);
}

static void set_message(const char *text)
{
    size_t n = strlen(text);
    if (n >= sizeof(s_notice)) n = sizeof(s_notice) - 1u;
    memcpy(s_notice, text, n);
    s_notice[n] = '\0';
    if (s_message) lv_label_set_text(s_message, text);
}

static void set_apply_enabled(bool enabled)
{
    if (!s_apply_button) return;
    if (enabled) lv_obj_clear_state(s_apply_button, LV_STATE_DISABLED);
    else lv_obj_add_state(s_apply_button, LV_STATE_DISABLED);
}

static void save_selection(void)
{
    if (s_count <= 0 || s_selected < 0 || s_selected >= s_count) return;
    if (s_is_folder[s_selected]) return;
    char path[FOLDER_PATH_CAPACITY + NAME_CAPACITY + 2u];
    size_t n = 0;
    if (s_folder_path[0]) {
        n = strlen(s_folder_path);
        memcpy(path, s_folder_path, n);
        path[n++] = '/';
    }
    size_t name_len = strlen(s_names[s_selected]);
    memcpy(path + n, s_names[s_selected], name_len + 1u);
    hb_fs_write(SELECTION_FILE, path, (uint32_t)(n + name_len));
}

static void restore_selection(void)
{
    char saved[FOLDER_PATH_CAPACITY + NAME_CAPACITY + 2u];
    uint32_t n = hb_fs_read(SELECTION_FILE, saved, sizeof(saved) - 1u);
    if (n >= sizeof(saved)) n = sizeof(saved) - 1u;
    saved[n] = '\0';
    size_t prefix_len = strlen(s_folder_path);
    if (prefix_len) {
        if (strncmp(saved, s_folder_path, prefix_len) != 0 || saved[prefix_len] != '/') {
            s_selected = 0;
            return;
        }
    }
    const char *selected_name = saved + prefix_len + (prefix_len ? 1u : 0u);
    for (int i = 0; i < s_count; ++i) {
        if (!s_is_folder[i] && strcmp(selected_name, s_names[i]) == 0) {
            s_selected = i;
            return;
        }
    }
    s_selected = 0;
}

static bool entry_precedes(int a, int b)
{
    if (s_is_folder[a] != s_is_folder[b]) return s_is_folder[a];
    int order = compare_names_folded(s_names[a], s_names[b]);
    if (order != 0) return order < 0;
    return strcmp(s_names[a], s_names[b]) < 0;
}

static void sort_wallpaper_entries(void)
{
    for (int i = 1; i < s_count; ++i) {
        int j = i;
        while (j > 0 && entry_precedes(j, j - 1)) {
            char name[NAME_CAPACITY];
            memcpy(name, s_names[j], sizeof(name));
            memcpy(s_names[j], s_names[j - 1], sizeof(name));
            memcpy(s_names[j - 1], name, sizeof(name));
            bool is_folder = s_is_folder[j];
            s_is_folder[j] = s_is_folder[j - 1];
            s_is_folder[j - 1] = is_folder;
            --j;
        }
    }
}

static bool safe_relative_folder(const char *path)
{
    const char *part = path;
    for (const char *p = path;; ++p) {
        if (*p == '/' || *p == '\0') {
            size_t len = (size_t)(p - part);
            if (len == 0 || (len == 1 && part[0] == '.') ||
                (len == 2 && part[0] == '.' && part[1] == '.')) return false;
            if (*p == '\0') return true;
            part = p + 1;
        }
    }
}

static void restore_folder(void)
{
    char saved[FOLDER_PATH_CAPACITY];
    uint32_t n = hb_fs_read(FOLDER_FILE, saved, sizeof(saved) - 1u);
    if (n == 0 || n >= sizeof(saved)) return;
    saved[n] = '\0';
    if (!safe_relative_folder(saved)) return;
    char absolute[sizeof(WALLPAPER_DIR) + FOLDER_PATH_CAPACITY + 2u];
    size_t root_len = sizeof(WALLPAPER_DIR) - 1u;
    memcpy(absolute, WALLPAPER_DIR, root_len);
    absolute[root_len] = '/';
    memcpy(absolute + root_len + 1u, saved, n + 1u);
    hb_dir_t dir;
    if (!hb_fs_dir_open(&dir, absolute, false)) return;
    hb_fs_dir_close(&dir);
    memcpy(s_folder_path, saved, n + 1u);
}

static void scan_wallpapers(void)
{
    s_count = 0;
    /* Drop the previous folder's thumbnails before replacing them.  The
     * list makes a new block below, but an empty folder makes no block:
     * without this free its bytes stayed in HB_APP_AUX_BLOCK with no owner. */
    if (s_thumb_bytes || s_thumb_pixels) themer_block_free();
    s_thumb_bytes = 0;
    s_thumb_pixels = NULL;
    memset(s_thumb_ready, 0, sizeof(s_thumb_ready));
    hb_fs_mkdir("/Data/Themer");
    hb_fs_mkdir(WALLPAPER_DIR);
    hb_dir_t dir;
    char current[FOLDER_PATH_CAPACITY + sizeof(WALLPAPER_DIR) + 2u];
    size_t root_len = sizeof(WALLPAPER_DIR) - 1u;
    memcpy(current, WALLPAPER_DIR, root_len);
    size_t current_len = root_len;
    if (s_folder_path[0]) {
        current[current_len++] = '/';
        size_t rel_len = strlen(s_folder_path);
        memcpy(current + current_len, s_folder_path, rel_len + 1u);
    } else {
        current[current_len] = '\0';
    }
    if (!hb_fs_dir_open(&dir, current, false)) return;

    char name[NAME_CAPACITY];
    bool is_dir = false;
    while (s_count < MAX_WALLPAPERS &&
           hb_fs_dir_next(&dir, name, sizeof(name), &is_dir)) {
        if ((name[0] == '.' && (name[1] == '\0' || name[1] == '_' ||
             (name[1] == '.' && name[2] == '\0'))) ||
            (!is_dir && !is_wallpaper_name(name))) continue;
        size_t n = strlen(name);
        if (n == 0 || n >= NAME_CAPACITY) continue;
        memcpy(s_names[s_count], name, n + 1u);
        s_is_folder[s_count] = is_dir;
        ++s_count;
    }
    hb_fs_dir_close(&dir);
    sort_wallpaper_entries();
    restore_selection();
}

enum image_load_result {
    IMAGE_LOAD_OK,
    IMAGE_LOAD_UNSUPPORTED,
    IMAGE_LOAD_TOO_LARGE,
    IMAGE_LOAD_NO_MEMORY
};

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void cover_source_rect(uint32_t src_w, uint32_t src_h,
                              uint32_t *crop_x, uint32_t *crop_y,
                              uint32_t *crop_w, uint32_t *crop_h,
                              uint32_t *out_w, uint32_t *out_h)
{
    *crop_x = *crop_y = 0;
    *crop_w = src_w;
    *crop_h = src_h;
    if ((uint64_t)src_w * SCREEN_H >= (uint64_t)src_h * SCREEN_W) {
        *out_h = SCREEN_H;
        *out_w = (uint32_t)((uint64_t)src_w * SCREEN_H / src_h);
        if (*out_w > SOURCE_CANVAS_W) {
            *crop_w = (uint32_t)((uint64_t)src_h * SOURCE_CANVAS_W / SCREEN_H);
            *crop_x = (src_w - *crop_w) / 2u;
            *out_w = SOURCE_CANVAS_W;
        }
    } else {
        /* Very tall images are center cropped vertically to keep 100% zoom
         * full-screen standard portrait and landscape images remain whole */
        *crop_h = (uint32_t)((uint64_t)src_w * SCREEN_H / SCREEN_W);
        if (*crop_h > src_h) *crop_h = src_h;
        *crop_y = (src_h - *crop_h) / 2u;
        *out_w = SCREEN_W;
        *out_h = SCREEN_H;
    }
    if (*out_w == 0) *out_w = 1;
    if (*out_h == 0) *out_h = 1;
}

/* Rows are asked for in any order; NULL for one the thumbnail does not sample */
static uint8_t *canvas_row(uint32_t y)
{
    if (s_canvas_is_thumb) {
        uint32_t line = (y * THUMB_H + SCREEN_H - 1u) / SCREEN_H;
        if (line >= THUMB_H || line * SCREEN_H / THUMB_H != y) return NULL;
        y = line;
    }
    return s_canvas + (size_t)y * s_source_w * 3u;
}

static bool canvas_open(uint32_t width, uint32_t height, bool thumb)
{
    s_source_w = width;
    s_source_h = height;
    s_canvas_is_thumb = thumb;
    uint32_t bytes = width * (thumb ? THUMB_H : height) * 3u;
    if (thumb) {
        s_canvas = hb_os_alloc(bytes);
    } else {
        uint8_t *block = themer_block_resize(s_thumb_bytes + bytes, s_thumb_bytes);
        if (!block) {
            /* The list can make its thumbnails again */
            s_thumb_bytes = 0;
            memset(s_thumb_ready, 0, sizeof(s_thumb_ready));
            block = themer_block_resize(bytes, 0);
        }
        s_thumb_pixels = block && s_thumb_bytes ? block : NULL;
        s_canvas = block ? block + s_thumb_bytes : NULL;
    }
    if (s_canvas) memset(s_canvas, 0, bytes);
    return s_canvas != NULL;
}

static void canvas_close(void)
{
    if (!s_canvas) return;
    if (s_canvas_is_thumb) {
        hb_os_free(s_canvas);
    } else if (!s_thumb_bytes) {
        themer_block_free();
    } else {
        uint8_t *block = themer_block_resize(s_thumb_bytes, s_thumb_bytes);
        if (block) s_thumb_pixels = block;      /* otherwise the large block stays for now */
    }
    s_canvas = NULL;
}

/* Scales a picture to the canvas from its rows, which arrive one at a time */
typedef struct {
    uint32_t src_w, src_h;
    uint32_t crop_x, crop_y, crop_w, crop_h;
    uint32_t next;                  /* the canvas row being waited for, counted from the end when bottom_up */
    bool bottom_up;
    uint32_t bmp_pixel;             /* bytes per pixel of a BMP row; 0 for PNG */
    int16_t *map;                   /* interlaced PNG: first and last target of each column, then of each row */
    uint8_t previous[SOURCE_CANVAS_W * 4u];
} resize_state_t;

static void resize_begin(resize_state_t *state, uint32_t width, uint32_t height,
                         uint32_t *out_w, uint32_t *out_h)
{
    memset(state, 0, sizeof(*state));
    state->src_w = width;
    state->src_h = height;
    cover_source_rect(width, height, &state->crop_x, &state->crop_y,
                      &state->crop_w, &state->crop_h, out_w, out_h);
}

static void png_make_axis_map(uint32_t source_size, uint32_t crop_start,
                              uint32_t crop_size, uint32_t target_size,
                              int16_t *map)
{
    for (uint32_t i = 0; i < source_size; ++i) map[2u * i] = map[2u * i + 1u] = -1;
    for (uint32_t target = 0; target < target_size; ++target) {
        uint32_t source = crop_start + (uint32_t)((uint64_t)target * crop_size / target_size);
        if (source >= source_size) source = source_size - 1u;
        if (map[2u * source] < 0) map[2u * source] = (int16_t)target;
        map[2u * source + 1u] = (int16_t)target;
    }
}

/* The two source positions around the center of target pixel i, and the 16-bit weight of the second */
typedef struct {
    uint32_t first, second, weight;
} source_span_t;

static source_span_t source_span(uint32_t i, uint32_t target, uint32_t start,
                                 uint32_t crop, uint32_t size)
{
    int64_t at = ((int64_t)start << 16) +
        (int64_t)((((uint64_t)(2u * i + 1u) * crop) << 15) / target) - 32768;
    if (at < 0) at = 0;
    source_span_t span = {(uint32_t)(at >> 16), 0, (uint32_t)at & 0xffffu};
    if (span.first >= size) span.first = size - 1u;
    span.second = span.first + 1u < size ? span.first + 1u : span.first;
    return span;
}

static void source_pixel(const resize_state_t *state, const unsigned char *row, uint32_t x,
                         const themer_png_mode_t *mode, uint8_t rgba[4])
{
    if (!state->bmp_pixel) {
        themer_lodepng_raw_pixel(row, x, mode, rgba);
        return;
    }
    row += x * state->bmp_pixel;
    rgba[0] = row[2]; rgba[1] = row[1]; rgba[2] = row[0]; rgba[3] = 0xffu;
}

static uint8_t mix(uint32_t a, uint32_t b, uint32_t weight)
{
    return (uint8_t)((a * (65536u - weight) + b * weight) >> 16);
}

/* Transparent pixels are shown on black */
static void put_pixel(uint8_t *out, const uint8_t rgba[4])
{
    out[0] = (uint8_t)((rgba[2] * rgba[3] + 127u) / 255u);
    out[1] = (uint8_t)((rgba[1] * rgba[3] + 127u) / 255u);
    out[2] = (uint8_t)((rgba[0] * rgba[3] + 127u) / 255u);
}

static void spread_interlaced(resize_state_t *state, const unsigned char *row, unsigned width,
                              unsigned x_start, unsigned y, unsigned x_step,
                              const themer_png_mode_t *mode)
{
    const int16_t *columns = state->map, *rows = state->map + 2u * (state->src_w + y);
    if (rows[0] < 0) return;
    for (uint32_t i = 0; i < width; ++i) {
        uint32_t sx = x_start + i * x_step;
        if (sx >= state->src_w || columns[2u * sx] < 0) continue;
        uint8_t rgba[4];
        themer_lodepng_raw_pixel(row, i, mode, rgba);
        for (int32_t dy = rows[0]; dy <= rows[1]; ++dy) {
            uint8_t *out = canvas_row((uint32_t)dy);
            if (!out) continue;
            for (int32_t dx = columns[2u * sx]; dx <= columns[2u * sx + 1u]; ++dx)
                put_pixel(out + (uint32_t)dx * 3u, rgba);
        }
    }
}

static void resize_row(const unsigned char *row, unsigned row_index,
                       unsigned width, unsigned x_start, unsigned y_start,
                       unsigned x_step, unsigned y_step,
                       const themer_png_mode_t *mode, void *context)
{
    resize_state_t *state = (resize_state_t *)context;
    (void)y_step;
    if (y_start >= state->src_h) return;
    if (state->map) {
        spread_interlaced(state, row, width, x_start, y_start, x_step, mode);
        return;
    }
    uint8_t current[SOURCE_CANVAS_W * 4u];
    bool sampled = false;
    for (; state->next < s_source_h; ++state->next) {
        uint32_t y = state->bottom_up ? s_source_h - 1u - state->next : state->next;
        uint8_t *out = canvas_row(y);
        if (!out) continue;
        source_span_t rows = source_span(y, s_source_h, state->crop_y, state->crop_h, state->src_h);
        if (row_index != rows.first && row_index != rows.second) break;
        if (!sampled) {
            sampled = true;
            for (uint32_t x = 0; x < s_source_w; ++x) {
                source_span_t at = source_span(x, s_source_w, state->crop_x, state->crop_w, state->src_w);
                uint8_t left[4], right[4];
                source_pixel(state, row, at.first, mode, left);
                source_pixel(state, row, at.second, mode, right);
                for (uint32_t k = 0; k < 4u; ++k)
                    current[x * 4u + k] = mix(left[k], right[k], at.weight);
            }
        }
        if (row_index != (state->bottom_up ? rows.first : rows.second)) break;  /* its partner comes next */
        const uint8_t *top = row_index == rows.first ? current : state->previous;
        const uint8_t *bottom = row_index == rows.second ? current : state->previous;
        for (uint32_t x = 0; x < s_source_w; ++x) {
            uint8_t rgba[4];
            for (uint32_t k = 0; k < 4u; ++k)
                rgba[k] = mix(top[x * 4u + k], bottom[x * 4u + k], rows.weight);
            put_pixel(out + x * 3u, rgba);
        }
    }
    if (sampled) memcpy(state->previous, current, s_source_w * 4u);
}

static enum image_load_result load_png(const char *path, uint32_t file_size,
                                       const uint8_t head[54], bool thumb)
{
    uint32_t width = be32(head + 16u), height = be32(head + 20u);
    uint32_t channels = head[25] == 0u ? 1u : head[25] == 2u ? 3u :
                        head[25] == 3u ? 1u : head[25] == 4u ? 2u : 4u;
    bool interlaced = head[28] == 1u;
    s_png_width = width;
    s_png_height = height;
    s_png_decode_error = 0;
    s_png_reject_reason = 0;
    s_png_idat_joined = false;
    s_mem_need = s_mem_largest_need = 0;
    s_mem_free = hb_os_heap_free();
    s_mem_largest = hb_os_heap_largest();
    if (head[28] > 1u) return IMAGE_LOAD_UNSUPPORTED;
    if (!width || !height || width > 8192u || height > 8192u) s_png_reject_reason |= 1u;
    if ((uint64_t)width * height > MAX_SOURCE_PIXELS) s_png_reject_reason |= 2u;
    if (s_png_reject_reason) return IMAGE_LOAD_TOO_LARGE;

    /* The canvas stays, so it goes first: the rest is freed again and must not be left behind a gap */
    resize_state_t resize;
    uint32_t out_w, out_h;
    resize_begin(&resize, width, height, &out_w, &out_h);
    if (!canvas_open(out_w, out_h, thumb)) return IMAGE_LOAD_NO_MEMORY;
    uint8_t *file = (uint8_t *)hb_os_alloc(file_size);
    if (!file) return IMAGE_LOAD_NO_MEMORY;
    enum image_load_result result = IMAGE_LOAD_UNSUPPORTED;
    if (hb_fs_read_chunked(path, file, file_size) != file_size) goto done;
    s_png_idat_joined = themer_png_join_idat(file, &file_size);

    uint32_t row_bytes = (width * channels * head[24] + 7u) / 8u;
    uint32_t map_bytes = interlaced ? 2u * sizeof(int16_t) * (width + height) : 0u;
    /* Two rows, the window, the maps, and room for the Huffman tables and everyone else */
    s_mem_need = row_bytes * 2u + THEMER_PNG_WINDOW + map_bytes + 65536u + 262144u;
    s_mem_largest_need = LV_MAX(LV_MAX(row_bytes, THEMER_PNG_WINDOW), map_bytes) + 20480u;
    s_mem_free = hb_os_heap_free();
    s_mem_largest = hb_os_heap_largest();
    if (s_mem_free < s_mem_need) s_png_reject_reason |= 4u;
    if (s_mem_largest < s_mem_largest_need) s_png_reject_reason |= 8u;
    if (s_png_reject_reason) {
        result = IMAGE_LOAD_TOO_LARGE;
        goto done;
    }
    if (interlaced) {
        resize.map = (int16_t *)hb_os_alloc(map_bytes);
        if (!resize.map) {
            result = IMAGE_LOAD_NO_MEMORY;
            goto done;
        }
        png_make_axis_map(width, resize.crop_x, resize.crop_w, out_w, resize.map);
        png_make_axis_map(height, resize.crop_y, resize.crop_h, out_h, resize.map + 2u * width);
    }
    themer_png_mode_t mode;
    s_png_decode_error = themer_lodepng_decode_rows(file, file_size, &mode, resize_row, &resize);
    result = s_png_decode_error == 0u ? IMAGE_LOAD_OK :
             s_png_decode_error == 83u ? IMAGE_LOAD_NO_MEMORY : IMAGE_LOAD_UNSUPPORTED;
done:
    hb_os_free(resize.map);
    hb_os_free(file);
    return result;
}

typedef struct {
    resize_state_t resize;
    uint32_t skip;                  /* bytes left before the pixels */
    uint32_t stride, filled, row;   /* of the row being collected; row counts in file order */
    uint8_t *line;
} bmp_state_t;

static bool bmp_piece(const uint8_t *data, uint32_t size, void *context)
{
    bmp_state_t *state = (bmp_state_t *)context;
    if (state->skip >= size) {
        state->skip -= size;
        return true;
    }
    data += state->skip;
    size -= state->skip;
    state->skip = 0;
    while (size && state->row < state->resize.src_h) {
        uint32_t part = LV_MIN(size, state->stride - state->filled);
        memcpy(state->line + state->filled, data, part);
        data += part;
        size -= part;
        state->filled += part;
        if (state->filled < state->stride) break;
        state->filled = 0;
        uint32_t y = state->resize.bottom_up ? state->resize.src_h - 1u - state->row : state->row;
        ++state->row;
        resize_row(state->line, y, state->resize.src_w, 0, y, 1, 1, NULL, &state->resize);
    }
    return state->row < state->resize.src_h;
}

static enum image_load_result load_bmp(const char *path, uint32_t file_size,
                                       const uint8_t head[54], bool thumb)
{
    uint32_t pixel_offset = le32(head + 10u);
    uint32_t dib_size = le32(head + 14u);
    int32_t signed_w = (int32_t)le32(head + 18u);
    int32_t signed_h = (int32_t)le32(head + 22u);
    uint16_t bpp = le16(head + 28u);
    if (dib_size < 40u || dib_size > file_size - 14u ||
        signed_w <= 0 || signed_h == 0 || signed_h == INT32_MIN ||
        le16(head + 26u) != 1u || (bpp != 24u && bpp != 32u) || le32(head + 30u) != 0u)
        return IMAGE_LOAD_UNSUPPORTED;
    uint32_t width = (uint32_t)signed_w;
    uint32_t height = (uint32_t)(signed_h < 0 ? -signed_h : signed_h);
    if (width > 8192u || height > 8192u || (uint64_t)width * height > MAX_SOURCE_PIXELS)
        return IMAGE_LOAD_TOO_LARGE;
    bmp_state_t state;
    uint32_t out_w, out_h;
    memset(&state, 0, sizeof(state));
    resize_begin(&state.resize, width, height, &out_w, &out_h);
    state.resize.bmp_pixel = bpp / 8u;
    state.resize.bottom_up = signed_h > 0;
    state.skip = pixel_offset;
    state.stride = (width * state.resize.bmp_pixel + 3u) & ~3u;
    if (pixel_offset > file_size || (uint64_t)state.stride * height > file_size - pixel_offset)
        return IMAGE_LOAD_UNSUPPORTED;
    if (!canvas_open(out_w, out_h, thumb)) return IMAGE_LOAD_NO_MEMORY;
    state.line = (uint8_t *)hb_os_alloc(state.stride + BMP_PIECE_BYTES);
    if (!state.line) return IMAGE_LOAD_NO_MEMORY;
    bool read_ok = hb_fs_read_pieces(path, state.line + state.stride,
                                     BMP_PIECE_BYTES, bmp_piece, &state);
    hb_os_free(state.line);
    return read_ok && state.row == height ? IMAGE_LOAD_OK : IMAGE_LOAD_UNSUPPORTED;
}

/* JPEG. An upright picture goes to the resizer row by row. A photo that the camera marked as turned or mirrored
 * is first put the right way up in memory, at the reduced size it was decoded at. */

typedef struct {
    resize_state_t resize;
    uint32_t w, h;                  /* as decoded */
    int orient;
    uint8_t *turned;                /* BGR, the right way up */
    uint8_t *line;                  /* one BGRX row */
} jpeg_state_t;

static void jpeg_row(void *context, const uint8_t *rgba, uint32_t y)
{
    jpeg_state_t *state = (jpeg_state_t *)context;
    if (state->orient == 1) {
        for (uint32_t x = 0; x < state->w; ++x) {
            state->line[4u * x] = rgba[4u * x + 2u];
            state->line[4u * x + 1u] = rgba[4u * x + 1u];
            state->line[4u * x + 2u] = rgba[4u * x];
        }
        resize_row(state->line, y, state->w, 0, y, 1, 1, NULL, &state->resize);
        return;
    }
    for (uint32_t x = 0; x < state->w; ++x) {
        uint32_t right = state->w - 1u - x, below = state->h - 1u - y, to_x, to_y;
        switch (state->orient) {
        case 2: to_x = right; to_y = y; break;
        case 3: to_x = right; to_y = below; break;
        case 4: to_x = x; to_y = below; break;
        case 5: to_x = y; to_y = x; break;
        case 6: to_x = below; to_y = x; break;
        case 7: to_x = below; to_y = right; break;
        default: to_x = y; to_y = right; break;    /* 8 */
        }
        uint8_t *out = state->turned + ((size_t)to_y * state->resize.src_w + to_x) * 3u;
        out[0] = rgba[4u * x + 2u];
        out[1] = rgba[4u * x + 1u];
        out[2] = rgba[4u * x];
    }
}

static enum image_load_result load_jpg(const char *path, uint32_t file_size, bool thumb)
{
    themer_jpg_info_t info;
    uint8_t *file = (uint8_t *)hb_os_alloc(file_size);
    if (!file) return IMAGE_LOAD_NO_MEMORY;
    if (hb_fs_read_chunked(path, file, file_size) != file_size) {
        hb_os_free(file);
        return IMAGE_LOAD_UNSUPPORTED;
    }
    int info_rc = themer_jpg_info(file, file_size, &info);
    if (info_rc == THEMER_JPG_NO_MEMORY) {
        hb_os_free(file);
        return IMAGE_LOAD_TOO_LARGE;
    }
    if (info_rc != THEMER_JPG_OK) {
        hb_os_free(file);
        return IMAGE_LOAD_UNSUPPORTED;
    }
    if ((uint64_t)info.w * info.h > MAX_SOURCE_PIXELS) {
        hb_os_free(file);
        return IMAGE_LOAD_TOO_LARGE;
    }

    bool sideways = info.orient >= 5;
    uint32_t full_w = sideways ? info.h : info.w, full_h = sideways ? info.w : info.h;
    jpeg_state_t state;
    uint32_t out_w, out_h;
    resize_begin(&state.resize, full_w, full_h, &out_w, &out_h);
    /* The smallest size that still has a source pixel for every pixel shown */
    uint32_t need_w = thumb ? THUMB_W : out_w, need_h = thumb ? THUMB_H : out_h;
    int n = 1;
    while (n < 8 && (state.resize.crop_w * (uint32_t)n < need_w * 8u ||
                     state.resize.crop_h * (uint32_t)n < need_h * 8u))
        n *= 2;
    state.w = (info.w * (uint32_t)n + 7u) / 8u;
    state.h = (info.h * (uint32_t)n + 7u) / 8u;
    state.orient = info.orient;
    uint32_t shown_w = sideways ? state.h : state.w, shown_h = sideways ? state.w : state.h;
    resize_begin(&state.resize, shown_w, shown_h, &out_w, &out_h);
    state.resize.bmp_pixel = state.orient == 1 ? 4u : 3u;
    if (!canvas_open(out_w, out_h, thumb)) {
        hb_os_free(file);
        return IMAGE_LOAD_NO_MEMORY;
    }

    enum image_load_result result = IMAGE_LOAD_NO_MEMORY;
    state.turned = state.line = NULL;
    if (state.orient == 1) {
        state.line = (uint8_t *)hb_os_alloc(state.w * 4u);
        if (!state.line) goto done;
    } else {
        state.turned = (uint8_t *)hb_os_alloc((size_t)shown_w * shown_h * 3u);
        if (!state.turned) goto done;
    }
    int status = themer_jpg_decode(file, file_size, n, jpeg_row, &state);
    result = status == THEMER_JPG_OK ? IMAGE_LOAD_OK :
             status == THEMER_JPG_NO_MEMORY ? IMAGE_LOAD_NO_MEMORY : IMAGE_LOAD_UNSUPPORTED;
    if (result == IMAGE_LOAD_OK && state.turned)
        for (uint32_t y = 0; y < shown_h; ++y)
            resize_row(state.turned + (size_t)y * shown_w * 3u, y, shown_w, 0, y, 1, 1, NULL, &state.resize);
done:
    hb_os_free(state.turned);
    hb_os_free(state.line);
    hb_os_free(file);
    return result;
}

/* Fills the canvas. After any other result than IMAGE_LOAD_OK there is none */
static enum image_load_result load_image(const char *path, bool thumb)
{
    static const uint8_t png_magic[8] = {0x89u, 'P', 'N', 'G', 0x0du, 0x0au, 0x1au, 0x0au};
    uint8_t head[54];
    uint32_t file_size = hb_fs_size(path);
    s_png_width = s_png_height = 0;
    canvas_close();
    if (file_size < sizeof(head) || file_size > MAX_IMAGE_FILE_BYTES ||
        hb_fs_read(path, head, sizeof(head)) != sizeof(head))
        return IMAGE_LOAD_UNSUPPORTED;
    enum image_load_result result = IMAGE_LOAD_UNSUPPORTED;
    if (memcmp(head, png_magic, sizeof(png_magic)) == 0 && memcmp(head + 12u, "IHDR", 4u) == 0)
        result = load_png(path, file_size, head, thumb);
    else if (head[0] == 'B' && head[1] == 'M')
        result = load_bmp(path, file_size, head, thumb);
    else if (head[0] == 0xffu && head[1] == 0xd8u)
        result = load_jpg(path, file_size, thumb);
    if (result != IMAGE_LOAD_OK) canvas_close();
    return result;
}

static void make_wallpaper_path(int index, char path[WALLPAPER_PATH_CAPACITY])
{
    const char prefix[] = WALLPAPER_DIR "/";
    size_t p = sizeof(prefix) - 1u;
    memcpy(path, prefix, p);
    if (s_folder_path[0]) {
        size_t folder_len = strlen(s_folder_path);
        memcpy(path + p, s_folder_path, folder_len);
        p += folder_len;
        path[p++] = '/';
    }
    memcpy(path + p, s_names[index], strlen(s_names[index]) + 1u);
}

/* From either canvas */
static void make_thumbnail(int index)
{
    if (!s_thumb_pixels || !s_canvas) return;
    uint8_t *pixels = s_thumb_pixels + (uint32_t)index * THUMB_BYTES;
    uint32_t center_x = s_source_w > SCREEN_W ? (s_source_w - SCREEN_W) / 2u : 0u;
    for (uint32_t y = 0; y < THUMB_H; ++y) {
        const uint8_t *row = canvas_row(y * SCREEN_H / THUMB_H);
        for (uint32_t x = 0; x < THUMB_W; ++x) {
            const uint8_t *p = row + (center_x + x * SCREEN_W / THUMB_W) * 3u;
            uint16_t r = (uint16_t)(p[2] >> 3);
            uint16_t g = (uint16_t)(p[1] >> 2);
            uint16_t b = (uint16_t)(p[0] >> 3);
            ((uint16_t *)pixels)[y * THUMB_W + x] =
                (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
    s_thumb_ready[index] = true;
}

/* Part of a row of the wallpaper as it is zoomed and moved, for the display and for the applied copy */
static void preview_row(uint32_t y, uint32_t x, uint32_t count, uint32_t *out)
{
    uint64_t crop_w = ((uint64_t)SCREEN_W << 16) * 256u / s_zoom;
    uint64_t crop_h = ((uint64_t)SCREEN_H << 16) * 256u / s_zoom;
    int64_t center_x = ((int64_t)s_source_w << 15) -
                       (((int64_t)s_pan_x << 16) * 256 / s_zoom);
    int64_t center_y = ((int64_t)s_source_h << 15) -
                       (((int64_t)s_pan_y << 16) * 256 / s_zoom);
    uint64_t step_x = crop_w / SCREEN_W;
    uint64_t step_y = crop_h / SCREEN_H;
    int64_t at = center_x - (int64_t)(crop_w / 2u) + (int64_t)(step_x / 2u + step_x * x);
    int64_t sy = (center_y - (int64_t)(crop_h / 2u) +
                  (int64_t)(step_y / 2u + step_y * y)) >> 16;
    const uint8_t *row = s_canvas && sy >= 0 && sy < (int64_t)s_source_h ?
        canvas_row((uint32_t)sy) : NULL;
    for (uint32_t i = 0; i < count; ++i, at += (int64_t)step_x) {
        int64_t sx = at >> 16;
        out[i] = 0xff000000u;
        if (row && sx >= 0 && sx < (int64_t)s_source_w) {
            const uint8_t *p = row + (uint32_t)sx * 3u;
            out[i] |= ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
        }
    }
}

static void on_draw_preview(lv_event_t *event)
{
    themer_draw_rows(event, preview_row);
}

static uint32_t quantize_dithered(uint32_t value, uint32_t levels, uint32_t threshold)
{
    uint32_t scaled = value * levels;
    uint32_t result = scaled / 255u;
    uint32_t remainder = scaled % 255u;
    if (result < levels && remainder * 16u > threshold * 255u) ++result;
    return result > levels ? levels : result;
}

static bool build_bmh(uint8_t *bmh, uint32_t image_id)
{
    if (!bmh) return false;
    memset(bmh, 0, BMH_TOTAL_BYTES);

    /* SilverDB 0x0064 header the format marker and row flags are required. */
    *(uint16_t *)(bmh + 0) = 0x0064u;
    *(uint16_t *)(bmh + 2) = 1u;
    *(uint16_t *)(bmh + 4) = (uint16_t)SCREEN_W;
    *(uint16_t *)(bmh + 6) = 8u;
    *(uint32_t *)(bmh + 16) = SCREEN_H;
    *(uint32_t *)(bmh + 20) = SCREEN_W;
    *(uint32_t *)(bmh + 24) = image_id;
    *(uint32_t *)(bmh + 28) = BMH_TOTAL_BYTES - BMH_HEADER_BYTES;

    uint8_t *payload = bmh + BMH_HEADER_BYTES;
    *(uint32_t *)payload = BMH_PALETTE_COUNT;
    uint8_t *palette = payload + 4u;
    for (uint32_t i = 0; i < BMH_PALETTE_COUNT; ++i) {
        uint32_t b5 = i % 6u;
        uint32_t g6 = (i / 6u) % 7u;
        uint32_t r5 = i / 42u;
        uint32_t r = (r5 * 255u + 2u) / 5u;
        uint32_t g = (g6 * 255u + 3u) / 6u;
        uint32_t b = (b5 * 255u + 2u) / 5u;
        *(uint32_t *)(palette + i * 4u) =
            0xff000000u | (r << 16) | (g << 8) | b; /* BGRA in memory */
    }

    uint8_t *indices = palette + BMH_PALETTE_COUNT * 4u;
    static const uint8_t bayer4x4[16] = {
        0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5
    };
    for (uint32_t y = 0; y < SCREEN_H; ++y) {
        uint32_t row[SCREEN_W];
        preview_row(y, 0, SCREEN_W, row);
        /* Reuse the preceding row's dither phase at the very bottom. The
         * Bayer matrix's next phase can turn a smooth gradient into a thin
         * high contrast color seam on the persisted wallpaper's last row */
        uint32_t dither_y = y == SCREEN_H - 1u ? y - 1u : y;
        for (uint32_t x = 0; x < SCREEN_W; ++x) {
            uint32_t threshold = bayer4x4[(dither_y & 3u) * 4u + (x & 3u)];
            uint32_t r5 = quantize_dithered((row[x] >> 16) & 0xffu, 5u, threshold);
            uint32_t g6 = quantize_dithered((row[x] >> 8) & 0xffu, 6u, threshold);
            uint32_t b5 = quantize_dithered(row[x] & 0xffu, 5u, threshold);
            *indices++ = (uint8_t)((r5 * 7u + g6) * 6u + b5);
        }
    }
    return true;
}

static volatile uint32_t *wallpaper_entry_for(uint32_t wallpaper_id)
{
    volatile uint32_t *head = (volatile uint32_t *)BMC_THIS;
    uint32_t first = head[0];
    uint32_t count = head[1];
    uint32_t table = head[2];
    if (first != WP_FIRST_ID || wallpaper_id < first || !table ||
        table < 0x08000000u || table >= 0x0c000000u)
        return 0;

    uint32_t index = wallpaper_id - first;
    if (index >= count || index > 100000u) return 0;
    return (volatile uint32_t *)(uintptr_t)table + index * BMC_ENTRY_WORDS;
}

static uint8_t *existing_themer_buffer(volatile uint32_t *entry,
                                       uint32_t wallpaper_id)
{
    uint32_t ptr = entry[0];
    if (!ptr || entry[1] != 0 || entry[2] != BMH_TOTAL_BYTES ||
        entry[3] != BMC_PINNED_REF || ptr < 0x08000000u ||
        ptr >= 0x0c000000u)
        return 0;

    uint8_t *bmh = (uint8_t *)(uintptr_t)ptr;
    uint32_t marker = *(uint32_t *)(bmh + BMH_TOTAL_BYTES);
    if (*(uint32_t *)(bmh + 24u) != wallpaper_id ||
        (marker != THEMER_BUFFER_MAGIC && marker != THEMER_BUFFER_MAGIC_V1) ||
        *(uint32_t *)(bmh + BMH_TOTAL_BYTES + 4u) != BMH_TOTAL_BYTES)
        return 0;
    return bmh;
}

static bool is_v2_themer_buffer(const uint8_t *buffer)
{
    return buffer &&
           *(uint32_t *)(buffer + BMH_TOTAL_BYTES) == THEMER_BUFFER_MAGIC;
}

typedef struct {
    volatile uint32_t *entry;
    uint8_t *buffer;
    uint32_t id;
    uint32_t stock_offset;
    uint32_t stock_size;
    uint32_t original_pointer;
    uint32_t original_refcount;
    bool allocated;
    bool reused;
} themer_patch_slot_t;

static bool validate_saved_bmh(const uint8_t *bmh)
{
    return le16(bmh) == 0x0064u && le16(bmh + 2u) == 1u &&
           le16(bmh + 4u) == SCREEN_W && le16(bmh + 6u) == 8u &&
           le32(bmh + 16u) == SCREEN_H && le32(bmh + 20u) == SCREEN_W &&
           le32(bmh + 28u) == BMH_TOTAL_BYTES - BMH_HEADER_BYTES &&
           le32(bmh + BMH_HEADER_BYTES) == BMH_PALETTE_COUNT;
}

static bool wallpaper_target_is_active(uint32_t id)
{
    for (uint32_t i = 0; i < s_wallpaper_target_count; ++i)
        if (s_wallpaper_targets[i].id == id) return true;
    return false;
}

static void recycle_inactive_wallpaper_buffers(
    const themer_wallpaper_target_t *previous, uint32_t previous_count)
{
    for (uint32_t i = 0; i < previous_count; ++i) {
        if (wallpaper_target_is_active(previous[i].id)) continue;
        volatile uint32_t *entry = wallpaper_entry_for(previous[i].id);
        if (!entry) continue;
        uint8_t *buffer = existing_themer_buffer(entry, previous[i].id);
        if (!buffer || !is_v2_themer_buffer(buffer)) continue;

        uint32_t offset = le32(buffer + BMH_TOTAL_BYTES + 8u);
        uint32_t size = le32(buffer + BMH_TOTAL_BYTES + 12u);
        uint32_t pointer = le32(buffer + BMH_TOTAL_BYTES + 16u);
        uint32_t refcount = le32(buffer + BMH_TOTAL_BYTES + 20u);
        __asm__ volatile("dmb sy" ::: "memory");
        entry[0] = pointer;
        entry[1] = offset;
        entry[2] = size;
        entry[3] = refcount;
        __asm__ volatile("dmb sy" ::: "memory");

        if (s_retarget_reuse_count <
            sizeof(s_retarget_reuse_pool) / sizeof(s_retarget_reuse_pool[0]))
            s_retarget_reuse_pool[s_retarget_reuse_count++] = buffer;
    }
}

/* Install one saved image into the four styles for the active system color and
 * its neutral wallpaper. Preserve each resource's own offset and encoded size */
static bool install_bmh_in_all_wallpaper_slots(const uint8_t *source)
{
    if (!source || !validate_saved_bmh(source) || s_wallpaper_target_count == 0u)
        return false;
    themer_patch_slot_t slots[MAX_WALLPAPER_TARGETS];
    uint32_t slot_count = 0;

    for (uint32_t i = 0; i < s_wallpaper_target_count; ++i) {
        const themer_wallpaper_target_t *target = &s_wallpaper_targets[i];
        volatile uint32_t *entry = wallpaper_entry_for(target->id);
        if (!entry) goto fail;

        uint8_t *old_buffer = existing_themer_buffer(entry, target->id);
        bool old_v1 = old_buffer && !is_v2_themer_buffer(old_buffer);
        uint8_t *buffer = old_v1 ? 0 : old_buffer;
        bool reused = false;
        bool allocated = false;
        uint32_t offset, stock_size, original_pointer, original_refcount;
        if (old_buffer) {
            offset = *(uint32_t *)(old_buffer + BMH_TOTAL_BYTES + 8u);
            stock_size = *(uint32_t *)(old_buffer + BMH_TOTAL_BYTES + 12u);
            original_pointer = is_v2_themer_buffer(old_buffer)
                ? *(uint32_t *)(old_buffer + BMH_TOTAL_BYTES + 16u) : 0u;
            original_refcount = is_v2_themer_buffer(old_buffer)
                ? *(uint32_t *)(old_buffer + BMH_TOTAL_BYTES + 20u) : 0u;
        } else {
            /* The native rows have style specific encoded sizes. A pinned row
             * without our trailer belongs to another component and is left
             * untouched */
            if (entry[1] == 0u || entry[2] == 0u ||
                entry[3] == BMC_PINNED_REF) goto fail;
            offset = entry[1];
            stock_size = entry[2];
            original_pointer = entry[0];
            original_refcount = entry[3];
        }
        if (slot_count >= MAX_WALLPAPER_TARGETS) goto fail;
        if (offset == 0u) offset = target->stock_offset;
        if (!offset || !stock_size) goto fail;
        if (!buffer) {
            if (!old_v1 && entry[3] == BMC_PINNED_REF) goto fail;
            if (s_retarget_reuse_count > 0u) {
                buffer = s_retarget_reuse_pool[s_retarget_reuse_count - 1u];
                reused = true;
            } else {
                if (hb_os_heap_largest() < BMH_ALLOC_BYTES + 65536u)
                    goto fail;
                buffer = (uint8_t *)hb_os_alloc(BMH_ALLOC_BYTES);
                if (!buffer) goto fail;
                allocated = true;
            }
        }
        slots[slot_count].entry = entry;
        slots[slot_count].buffer = buffer;
        slots[slot_count].id = target->id;
        slots[slot_count].stock_offset = offset;
        slots[slot_count].stock_size = stock_size;
        slots[slot_count].original_pointer = original_pointer;
        slots[slot_count].original_refcount = original_refcount;
        slots[slot_count].allocated = allocated;
        slots[slot_count].reused = reused;
        ++slot_count;
    }
    if (slot_count == 0u) goto fail;

    for (uint32_t i = 0; i < slot_count; ++i) {
        uint8_t *buffer = slots[i].buffer;
        memcpy(buffer, source, BMH_TOTAL_BYTES);
        *(uint32_t *)(buffer + 24u) = slots[i].id;
        *(uint32_t *)(buffer + BMH_TOTAL_BYTES) = THEMER_BUFFER_MAGIC;
        *(uint32_t *)(buffer + BMH_TOTAL_BYTES + 4u) = BMH_TOTAL_BYTES;
        *(uint32_t *)(buffer + BMH_TOTAL_BYTES + 8u) = slots[i].stock_offset;
        *(uint32_t *)(buffer + BMH_TOTAL_BYTES + 12u) = slots[i].stock_size;
        *(uint32_t *)(buffer + BMH_TOTAL_BYTES + 16u) = slots[i].original_pointer;
        *(uint32_t *)(buffer + BMH_TOTAL_BYTES + 20u) = slots[i].original_refcount;
    }

    __asm__ volatile("dmb sy" ::: "memory");
    uint32_t reused_count = 0;
    for (uint32_t i = 0; i < slot_count; ++i) {
        volatile uint32_t *entry = slots[i].entry;
        entry[1] = 0;
        entry[2] = BMH_TOTAL_BYTES;
        entry[0] = (uint32_t)(uintptr_t)slots[i].buffer;
        entry[3] = BMC_PINNED_REF;
        if (slots[i].reused) ++reused_count;
    }
    __asm__ volatile("dmb sy" ::: "memory");
    if (reused_count <= s_retarget_reuse_count)
        s_retarget_reuse_count -= reused_count;
    return true;

fail:
    for (uint32_t i = 0; i < slot_count; ++i)
        if (slots[i].allocated) hb_os_free(slots[i].buffer);
    return false;
}

/* Follow the current system color override and replace all wallpaper choices
 * for that color whenever it changes */
static bool retarget_saved_wallpaper(void)
{
    if (!select_wallpaper_targets()) return false;
    if (!hb_fs_exists(PERSISTED_BMH_FILE)) return true;
    if (hb_fs_size(PERSISTED_BMH_FILE) != BMH_TOTAL_BYTES) return false;
    uint8_t *saved = (uint8_t *)hb_os_alloc(BMH_ALLOC_BYTES);
    if (!saved) return false;
    bool ok = hb_fs_read(PERSISTED_BMH_FILE, saved, BMH_TOTAL_BYTES) == BMH_TOTAL_BYTES &&
              validate_saved_bmh(saved) && install_bmh_in_all_wallpaper_slots(saved);
    hb_os_free(saved);
    return ok;
}

static bool apply_selected_wallpaper(void)
{
    if (!select_wallpaper_targets()) {
        set_message("The current system wallpaper could not be read");
        return false;
    }
    uint8_t *buffer = (uint8_t *)hb_os_alloc(BMH_ALLOC_BYTES);
    if (!buffer) {
        set_message("The wallpaper buffer could not be allocated");
        return false;
    }
    if (!build_bmh(buffer, s_wallpaper_targets[0].id)) {
        set_message("The wallpaper could not be prepared");
        hb_os_free(buffer);
        return false;
    }
    if (!install_bmh_in_all_wallpaper_slots(buffer)) {
        hb_os_free(buffer);
        set_message("Wallpaper slots could not be updated safely");
        return false;
    }

    save_selection();
    bool saved = hb_fs_write(PERSISTED_BMH_FILE, buffer, BMH_TOTAL_BYTES);
    hb_os_free(buffer);
    if (saved) {
        set_message("Applied and saved for the next restart");
    } else {
        hb_fs_remove(PERSISTED_BMH_FILE);
        set_message("Applied for now; restart copies could not be saved");
    }
    return true;
}

static bool restore_stock_wallpaper(void)
{
    bool restored = false;
    /* Do not free old buffers: Home may still hold frame references */
    __asm__ volatile("dmb sy" ::: "memory");
    for (uint32_t i = 0; i < s_wallpaper_target_count; ++i) {
        const themer_wallpaper_target_t *target = &s_wallpaper_targets[i];
        volatile uint32_t *entry = wallpaper_entry_for(target->id);
        if (!entry) continue;
        uint8_t *buffer = existing_themer_buffer(entry, target->id);
        if (!buffer) continue;
        uint32_t offset = *(uint32_t *)(buffer + BMH_TOTAL_BYTES + 8u);
        uint32_t size = *(uint32_t *)(buffer + BMH_TOTAL_BYTES + 12u);
        if (!offset || !size) continue;
        entry[0] = is_v2_themer_buffer(buffer)
            ? *(uint32_t *)(buffer + BMH_TOTAL_BYTES + 16u) : 0u;
        entry[1] = offset;
        entry[2] = size;
        entry[3] = is_v2_themer_buffer(buffer)
            ? *(uint32_t *)(buffer + BMH_TOTAL_BYTES + 20u) : 0u;
        restored = true;
    }
    __asm__ volatile("dmb sy" ::: "memory");

    bool cleared = true;
    if (hb_fs_exists(PERSISTED_BMH_FILE) && !hb_fs_remove(PERSISTED_BMH_FILE))
        cleared = false;
    if (!restored)
        set_message("No Themer wallpaper cache was active");
    else if (!cleared)
        set_message("Restored for now; saved copies could not be cleared");
    else
        set_message("Original restored; it will stay after restart");
    return true;
}

static lv_color_t c(uint32_t rgb) { return lv_color_hex(rgb); }

static void style_button(lv_obj_t *button, bool primary)
{
    lv_obj_set_style_radius(button, 9, 0);
    lv_obj_set_style_bg_color(button, c(primary ? 0x007AFF : 0xFFFFFF), 0);
    lv_obj_set_style_bg_color(button, c(primary ? 0x0062CC : 0xE5E5EA), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(button, primary ? 0 : 1, 0);
    lv_obj_set_style_border_color(button, c(0xD1D1D6), 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
}

static lv_obj_t *make_text(lv_obj_t *parent, const char *value, uint32_t color,
                           const lv_font_t *font)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, value);
    lv_obj_set_style_text_color(label, c(color), 0);
    lv_obj_set_style_text_font(label, font, 0);
    return label;
}

static lv_obj_t *make_header(lv_obj_t *screen, const char *title, bool back,
                            lv_event_cb_t back_cb)
{
    lv_obj_t *bar = lv_obj_create(screen);
    lv_obj_set_size(bar, 240, 48);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, c(0xF2F2F7), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *name = make_text(bar, title, 0x1C1C1E, &lv_font_montserrat_16);
    if (back) {
        /* Reserve the left edge for the back button and clip long folder
         * titles cleanly instead of letting them run underneath it */
        lv_obj_set_width(name, 168);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_align(name, LV_ALIGN_CENTER, 31, 0);
    } else {
        lv_obj_align(name, LV_ALIGN_CENTER, 0, 0);
    }
    if (back) {
        lv_obj_t *button = lv_button_create(bar);
        lv_obj_set_size(button, 62, 44);
        lv_obj_align(button, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
        lv_obj_set_style_shadow_width(button, 0, 0);
        lv_obj_set_style_border_width(button, 0, 0);
        lv_obj_add_event_cb(button, back_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *back_text = make_text(button, LV_SYMBOL_LEFT, 0x007AFF,
                                        &lv_font_montserrat_16);
        lv_obj_center(back_text);
    }
    lv_obj_t *line = lv_obj_create(bar);
    lv_obj_set_size(line, 240, 1);
    lv_obj_align(line, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(line, c(0xD1D1D6), 0);
    lv_obj_set_style_border_width(line, 0, 0);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return name;
}

static lv_obj_t *make_menu_button(lv_obj_t *parent, const char *symbol,
                                  const char *text, int y, lv_event_cb_t callback)
{
    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_size(button, 216, 46);
    lv_obj_align(button, LV_ALIGN_TOP_MID, 0, y);
    style_button(button, false);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, NULL);
    lv_obj_t *icon = make_text(button, symbol, 0x007AFF, &lv_font_montserrat_20);
    lv_obj_set_size(icon, 24, 24);
    lv_obj_set_style_text_align(icon, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 4, 0);
    lv_obj_t *label = make_text(button, text, 0x007AFF, &lv_font_montserrat_16);
    lv_obj_align(label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *chevron = make_text(button, LV_SYMBOL_RIGHT, 0x8E8E93,
                                  &lv_font_montserrat_14);
    lv_obj_align(chevron, LV_ALIGN_RIGHT_MID, -4, 0);
    return button;
}

static void show_home(void);
static void show_wallpaper_list(void);
static void show_wallpaper_preview(void);
static void show_color_picker(void);
static void show_credits(void);
static void save_current_folder(void);

static void on_home_icons(lv_event_t *event)
{
    if (themer_icons_open(s_root_screen, show_home)) return;
    lv_obj_t *label = lv_obj_get_child(lv_event_get_current_target_obj(event), 1);
    lv_label_set_text(label, "Not enough memory");
}

static void on_home_visibility(lv_event_t *event)
{
    if (themer_visibility_open(s_root_screen, show_home)) return;
    lv_obj_t *label = lv_obj_get_child(lv_event_get_current_target_obj(event), 1);
    lv_label_set_text(label, "Not enough memory");
}

static void on_home_wallpapers(lv_event_t *event)
{
    (void)event;
    /* Every visit starts at Wallpapers root, remember folders for navigation
     * within one visit only, so a prior folder cannot hijack this entry point */
    s_folder_path[0] = '\0';
    save_current_folder();
    scan_wallpapers();
    (void)select_wallpaper_targets();
    show_wallpaper_list();
}

static void on_home_colors(lv_event_t *event)
{
    (void)event;
    (void)ensure_default_device_color();
    show_color_picker();
}

static void on_home_credits(lv_event_t *event)
{
    (void)event;
    show_credits();
}

static void on_device_color_row(lv_event_t *event)
{
    int color = (int)(intptr_t)lv_event_get_user_data(event);
    if (color < 0 || color >= DEVICE_COLOR_COUNT) return;
    if (s_default_device_color < 0 && !ensure_default_device_color()) return;

    bool saved;
    if (color == s_default_device_color) {
        saved = !hb_fs_exists(DEVCOLOR_FILE) || hb_fs_remove(DEVCOLOR_FILE);
    } else {
        char value[2];
        uint32_t len = 1;
        if (color >= 10) {
            value[0] = (char)('0' + color / 10);
            value[1] = (char)('0' + color % 10);
            len = 2;
        } else {
            value[0] = (char)('0' + color);
        }
        saved = hb_fs_write(DEVCOLOR_FILE, value, len);
    }
    if (!saved) return;

    themer_wallpaper_target_t previous[MAX_WALLPAPER_TARGETS];
    uint32_t previous_count = s_wallpaper_target_count;
    if (previous_count > MAX_WALLPAPER_TARGETS) previous_count = MAX_WALLPAPER_TARGETS;
    memcpy(previous, s_wallpaper_targets,
           previous_count * sizeof(themer_wallpaper_target_t));

    hb_devcolor_set(color);
    if (select_wallpaper_targets()) {
        recycle_inactive_wallpaper_buffers(previous, previous_count);
        (void)retarget_saved_wallpaper();
    }
    show_color_picker();
}

static void on_back_home(lv_event_t *event)
{
    (void)event;
    show_home();
}

static void save_current_folder(void)
{
    if (s_folder_path[0])
        hb_fs_write(FOLDER_FILE, s_folder_path, (uint32_t)strlen(s_folder_path));
    else if (hb_fs_exists(FOLDER_FILE))
        hb_fs_remove(FOLDER_FILE);
}

static void on_back_wallpapers(lv_event_t *event)
{
    (void)event;
    if (!s_folder_path[0]) {
        show_home();
        return;
    }
    char *slash = NULL;
    for (char *p = s_folder_path; *p; ++p)
        if (*p == '/') slash = p;
    if (slash) *slash = '\0';
    else s_folder_path[0] = '\0';
    save_current_folder();
    scan_wallpapers();
    show_wallpaper_list();
}

static void on_reset_original(lv_event_t *event)
{
    (void)event;
    if (restore_stock_wallpaper()) set_message("Original wallpaper restored");
}

static void on_wallpaper_row(lv_event_t *event)
{
    int index = (int)(intptr_t)lv_event_get_user_data(event);
    if (index < 0 || index >= s_count) return;
    if (s_is_folder[index]) {
        size_t folder_len = strlen(s_folder_path);
        size_t name_len = strlen(s_names[index]);
        size_t extra = name_len + (folder_len ? 1u : 0u);
        if (folder_len + extra >= sizeof(s_folder_path)) {
            set_message("Folder path is too long");
            return;
        }
        if (folder_len) s_folder_path[folder_len++] = '/';
        memcpy(s_folder_path + folder_len, s_names[index], name_len + 1u);
        save_current_folder();
        scan_wallpapers();
        show_wallpaper_list();
        return;
    }
    s_selected = index;
    show_wallpaper_preview();
}

static void set_preview_transform(void)
{
    if (!s_image) return;
    if (s_rendered_zoom == s_zoom && s_rendered_pan_x == s_pan_x &&
        s_rendered_pan_y == s_pan_y) return;
    /* LVGL's software image scaling expands a fullscreen buffer and stalls the
     * Nano; preview_row picks the pixels while the image is drawn instead */
    lv_obj_invalidate(s_image);
    s_rendered_zoom = s_zoom;
    s_rendered_pan_x = s_pan_x;
    s_rendered_pan_y = s_pan_y;
}

static int32_t clamp32(int32_t value, int32_t low, int32_t high)
{
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

static void preview_pan_limits(int32_t *max_x, int32_t *max_y)
{
    int32_t shown_w = (int32_t)((uint64_t)s_source_w * s_zoom / 256u);
    int32_t shown_h = (int32_t)((uint64_t)s_source_h * s_zoom / 256u);
    int32_t dx = shown_w - (int32_t)SCREEN_W;
    int32_t dy = shown_h - (int32_t)SCREEN_H;
    *max_x = (dx < 0 ? -dx : dx) / 2;
    *max_y = (dy < 0 ? -dy : dy) / 2;
}

static uint32_t distance_xy(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    int64_t dx = x1 - x0, dy = y1 - y0;
    uint64_t n = (uint64_t)(dx * dx + dy * dy);
    uint64_t bit = 1ull << 62;
    uint64_t root = 0;
    while (bit > n) bit >>= 2;
    while (bit) {
        if (n >= root + bit) {
            n -= root + bit;
            root = (root >> 1) + bit;
        } else root >>= 1;
        bit >>= 2;
    }
    return (uint32_t)root;
}

static void on_preview_frame(void)
{
    if (!s_in_preview) return;

    hb_touch_t touches[HB_MAX_FINGERS];
    hb_touch_drain_all();
    int count = hb_touch_poll_multi(touches);
    int active[HB_MAX_FINGERS], n = 0;
    for (int i = 0; i < count; ++i) {
        /* Match NanoApps Sensors app: its live multi touch view treats
         * slots with status 0 or 2 as held. Status 1 is not an active slot */
        if ((touches[i].status == 0u || touches[i].status == 2u) &&
            touches[i].y < (int16_t)(SCREEN_H - 58u))
            active[n++] = i;
    }

    /* The resident-latched mailbox is the reliable event path used by the
     * LVGL input driver merge its newest first finger coordinate with the
     * per-slot queue so single finger drag doesn't depend on transient queue
     * samples. Multi finger coordinates still come from the eight slots */
    hb_touch_state_t mailbox;
    if (hb_touch_mb_read(&mailbox) && mailbox.down &&
        mailbox.y < (int)(SCREEN_H - 58u)) {
        if (n == 0) {
            touches[0].x = (int16_t)mailbox.x;
            touches[0].y = (int16_t)mailbox.y;
            touches[0].status = 0;
            active[n++] = 0;
        } else {
            int nearest = 0;
            uint32_t nearest_distance = UINT32_MAX;
            for (int i = 0; i < n; ++i) {
                hb_touch_t *p = &touches[active[i]];
                uint32_t d = distance_xy(p->x, p->y, mailbox.x, mailbox.y);
                if (d < nearest_distance) { nearest_distance = d; nearest = i; }
            }
            touches[active[nearest]].x = (int16_t)mailbox.x;
            touches[active[nearest]].y = (int16_t)mailbox.y;
        }
    }

    uint32_t shown_zoom = (uint32_t)((uint64_t)s_zoom * 100u / 256u);
    if (s_gesture_label && (shown_zoom != s_readout_zoom || n != s_readout_fingers)) {
        lv_label_set_text_fmt(s_gesture_label, "Zoom %d%%   Fingers %d", (int)shown_zoom, n);
        s_readout_zoom = shown_zoom;
        s_readout_fingers = n;
    }

    if (n >= 2) {
        hb_touch_t *a = &touches[active[0]], *b = &touches[active[1]];
        uint32_t distance = distance_xy(a->x, a->y, b->x, b->y);
        if (distance == 0) return;
        int32_t center_x = (a->x + b->x) / 2;
        int32_t center_y = (a->y + b->y) / 2;
        if (!s_pinch_active) {
            s_pinch_start_zoom = s_zoom;
            s_pinch_start_distance = distance;
            s_pinch_active = true;
            s_drag_active = false;
        } else {
            s_pan_x += center_x - s_touch_x;
            s_pan_y += center_y - s_touch_y;
        }
        s_touch_x = center_x;
        s_touch_y = center_y;
        uint32_t zoom = (uint32_t)((uint64_t)s_pinch_start_zoom * distance /
                                   s_pinch_start_distance);
        if (zoom < 256u) zoom = 256u;
        if (zoom > 1024u) zoom = 1024u;
        s_zoom = zoom;
        int32_t max_x, max_y;
        preview_pan_limits(&max_x, &max_y);
        s_pan_x = clamp32(s_pan_x, -max_x, max_x);
        s_pan_y = clamp32(s_pan_y, -max_y, max_y);
        set_preview_transform();
        return;
    }

    if (s_pinch_active) {
        s_pinch_active = false;
        if (n == 1) {
            s_touch_x = touches[active[0]].x;
            s_touch_y = touches[active[0]].y;
            s_drag_active = true;
        }
        return;
    }
    if (n == 1 && !s_drag_active) {
        s_touch_x = touches[active[0]].x;
        s_touch_y = touches[active[0]].y;
        s_drag_active = true;
    }
    if (n == 1 && s_drag_active) {
        hb_touch_t *p = &touches[active[0]];
        s_pan_x += p->x - s_touch_x;
        s_pan_y += p->y - s_touch_y;
        s_touch_x = p->x;
        s_touch_y = p->y;
        int32_t max_x, max_y;
        preview_pan_limits(&max_x, &max_y);
        s_pan_x = clamp32(s_pan_x, -max_x, max_x);
        s_pan_y = clamp32(s_pan_y, -max_y, max_y);
        set_preview_transform();
    } else if (n == 0) {
        s_drag_active = false;
        if (s_rendered_zoom != s_zoom || s_rendered_pan_x != s_pan_x ||
            s_rendered_pan_y != s_pan_y) set_preview_transform();
    }
}

static void on_cancel_preview(lv_event_t *event)
{
    (void)event;
    show_wallpaper_list();
}

static void on_apply_preview(lv_event_t *event)
{
    (void)event;
    if (!s_preview_ready) return;
    if (apply_selected_wallpaper()) {
        set_message("Wallpaper applied");
        show_wallpaper_list();
    }
}

static void show_home(void)
{
    lv_obj_clean(s_root_screen);
    s_message = NULL;
    canvas_close();
    themer_block_free();
    s_thumb_pixels = NULL;
    s_thumb_bytes = 0;
    memset(s_thumb_ready, 0, sizeof(s_thumb_ready));
    lv_obj_set_style_bg_color(s_root_screen, c(0xF2F2F7), 0);
    lv_obj_set_style_bg_opa(s_root_screen, LV_OPA_COVER, 0);
    make_header(s_root_screen, "Themer", false, NULL);

    make_menu_button(s_root_screen, LV_SYMBOL_IMAGE, "Wallpapers", 52,
                     on_home_wallpapers);
    make_menu_button(s_root_screen, LV_SYMBOL_LIST, "App Icons", 102,
                     on_home_icons);
    make_menu_button(s_root_screen, LV_SYMBOL_TINT, "System Color", 152,
                     on_home_colors);
    make_menu_button(s_root_screen, LV_SYMBOL_EYE_CLOSE, "Hide Apps", 202,
                     on_home_visibility);
    make_menu_button(s_root_screen, LV_SYMBOL_ENVELOPE, "Credits", 252,
                     on_home_credits);

    lv_obj_t *version = make_text(s_root_screen, "Version 6", 0x636366,
                                  &lv_font_montserrat_14);
    lv_obj_set_width(version, 240);
    lv_obj_set_style_text_align(version, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(version, LV_ALIGN_TOP_MID, 0, 338);
    lv_obj_t *brand_icon = lv_image_create(s_root_screen);
    lv_image_set_src(brand_icon, &themer_zanuzoss_icon);
    lv_obj_set_size(brand_icon, 38, 38);
    lv_obj_set_pos(brand_icon, 30, 368);

    lv_obj_t *brand_text = lv_image_create(s_root_screen);
    lv_image_set_src(brand_text, &themer_zanuzoss_text);
    lv_obj_set_size(brand_text, 132, 24);
    lv_obj_set_pos(brand_text, 78, 375);
}

static void show_credits(void)
{
    lv_obj_clean(s_root_screen);
    s_message = NULL;
    s_apply_button = NULL;
    s_preview_ready = false;
    s_in_preview = false;
    lv_obj_set_style_bg_color(s_root_screen, c(0xF2F2F7), 0);
    lv_obj_set_style_bg_opa(s_root_screen, LV_OPA_COVER, 0);
    lv_obj_t *title = make_header(s_root_screen, "Credits", true, on_back_home);
    /* The regular back-header leaves room on the left for the arrow.  This
     * title is short enough to sit at the true centre of the screen. */
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(title, LV_ALIGN_CENTER, 0, 0);

    lv_obj_t *intro = make_text(s_root_screen, "Other Themer contributors",
                                0x636366, &lv_font_montserrat_14);
    lv_obj_set_width(intro, 224);
    lv_obj_set_style_text_align(intro, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(intro, LV_ALIGN_TOP_MID, 0, 54);

    lv_obj_t *card = lv_obj_create(s_root_screen);
    lv_obj_set_size(card, 224, 294);
    lv_obj_set_pos(card, 8, 76);
    lv_obj_set_style_bg_color(card, c(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 10, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 10, 0);
    lv_obj_set_scroll_dir(card, LV_DIR_VER);

    char *credits = hb_os_alloc(CREDITS_MAX);
    uint32_t n = credits ? hb_fs_read(CREDITS_FILE, credits, CREDITS_MAX - 1u) : 0u;
    if (credits && n) {
        credits[n] = '\0';
        lv_obj_t *people = make_text(card, credits, 0x1C1C1E,
                                     &lv_font_montserrat_14);
        lv_obj_set_width(people, 204);
        lv_label_set_long_mode(people, LV_LABEL_LONG_WRAP);
    } else {
        lv_obj_t *missing = make_text(card, "Credits are not available.", 0x636366,
                                      &lv_font_montserrat_14);
        lv_obj_set_width(missing, 204);
        lv_label_set_long_mode(missing, LV_LABEL_LONG_WRAP);
    }
    hb_os_free(credits);

    lv_obj_t *help = make_text(s_root_screen,
        "Help make Themer better on GitHub:\ngithub.com/ZanuZoss/Themer",
        0x636366, &lv_font_montserrat_12);
    lv_obj_set_width(help, 224);
    lv_obj_set_style_text_align(help, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(help, LV_ALIGN_BOTTOM_MID, 0, -8);
}

static void show_color_picker(void)
{
    lv_obj_clean(s_root_screen);
    s_message = NULL;
    s_apply_button = NULL;
    s_preview_ready = false;
    s_in_preview = false;
    lv_obj_set_style_bg_color(s_root_screen, c(0xF2F2F7), 0);
    lv_obj_set_style_bg_opa(s_root_screen, LV_OPA_COVER, 0);
    make_header(s_root_screen, "System Color", true, on_back_home);

    lv_obj_t *list = lv_obj_create(s_root_screen);
    lv_obj_set_size(list, 240, 384);
    lv_obj_set_pos(list, 0, 48);
    lv_obj_set_style_bg_color(list, c(0xF2F2F7), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 1, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    int current = hb_devcolor_get();
    for (int position = 0; position < DEVICE_COLOR_COUNT; ++position) {
        int i = s_device_color_order[position];
        lv_obj_t *row = lv_button_create(list);
        lv_obj_set_size(row, 240, 48);
        lv_obj_set_pos(row, 0, position * 49);
        lv_obj_set_style_radius(row, 0, 0);
        lv_obj_set_style_bg_color(row, c(i == current ? 0xE5F0FF : 0xFFFFFF), 0);
        lv_obj_set_style_bg_color(row, c(0xE5E5EA), LV_STATE_PRESSED);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_add_event_cb(row, on_device_color_row, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);

        lv_obj_t *swatch = lv_obj_create(row);
        lv_obj_set_size(swatch, 18, 18);
        lv_obj_align(swatch, LV_ALIGN_LEFT_MID, 14, 0);
        lv_obj_set_style_radius(swatch, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(swatch, c(s_device_color_rgb[i]), 0);
        lv_obj_set_style_bg_opa(swatch, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(swatch, 1, 0);
        lv_obj_set_style_border_color(swatch, c(0xB8B8BD), 0);
        lv_obj_clear_flag(swatch, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *name = make_text(row, s_device_color_names[i], 0x1C1C1E,
                                   &lv_font_montserrat_14);
        lv_obj_set_width(name, 158);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        if (i == s_default_device_color)
            lv_label_set_text_fmt(name, "%s (Default)", s_device_color_names[i]);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 42, 0);
        if (i == current) {
            lv_obj_t *check = make_text(row, LV_SYMBOL_OK, 0x007AFF,
                                        &lv_font_montserrat_14);
            lv_obj_align(check, LV_ALIGN_RIGHT_MID, -14, 0);
        }
    }
}

static void show_wallpaper_list(void)
{
    lv_obj_clean(s_root_screen);
    s_message = NULL;
    s_apply_button = NULL;
    s_preview_ready = false;
    s_in_preview = false;
    s_gesture_label = NULL;
    /* Decode each supported source once, so every thumbnail is ready as soon
     * as the Wallpapers list appears. They are kept until the folder changes */
    canvas_close();
    if (!s_thumb_bytes && s_count) {
        s_thumb_pixels = themer_block_resize((uint32_t)s_count * THUMB_BYTES, 0);
        if (s_thumb_pixels) s_thumb_bytes = (uint32_t)s_count * THUMB_BYTES;
    }
    for (int i = 0; s_thumb_pixels && i < s_count; ++i) {
        if (s_thumb_ready[i] || !is_wallpaper_name(s_names[i])) continue;
        char path[WALLPAPER_PATH_CAPACITY];
        make_wallpaper_path(i, path);
        if (load_image(path, true) != IMAGE_LOAD_OK) continue;
        make_thumbnail(i);
        canvas_close();
    }
    lv_obj_set_style_bg_color(s_root_screen, c(0xF2F2F7), 0);
    lv_obj_set_style_bg_opa(s_root_screen, LV_OPA_COVER, 0);
    char folder_title[NAME_CAPACITY];
    const char *title = "Wallpapers";
    if (s_folder_path[0]) {
        const char *last = NULL;
        for (const char *p = s_folder_path; *p; ++p)
            if (*p == '/') last = p;
        if (last) ++last;
        title = last ? last : s_folder_path;
        size_t title_len = strlen(title);
        if (title_len >= sizeof(folder_title)) title_len = sizeof(folder_title) - 1u;
        memcpy(folder_title, title, title_len);
        folder_title[title_len] = '\0';
        title = folder_title;
    }
    make_header(s_root_screen, title, true, on_back_wallpapers);

    lv_obj_t *reset = lv_button_create(s_root_screen);
    lv_obj_set_size(reset, 224, 46);
    lv_obj_align(reset, LV_ALIGN_TOP_MID, 0, 54);
    style_button(reset, false);
    lv_obj_add_event_cb(reset, on_reset_original, LV_EVENT_CLICKED, NULL);
    lv_obj_t *reset_label = make_text(reset, "Reset to Original", 0xFF3B30,
                                      &lv_font_montserrat_16);
    lv_obj_align(reset_label, LV_ALIGN_LEFT_MID, 12, 0);
    lv_obj_t *reset_arrow = make_text(reset, LV_SYMBOL_RIGHT, 0x8E8E93,
                                      &lv_font_montserrat_14);
    lv_obj_align(reset_arrow, LV_ALIGN_RIGHT_MID, -10, 0);

    lv_obj_t *list = lv_obj_create(s_root_screen);
    lv_obj_set_size(list, 240, 324);
    lv_obj_set_pos(list, 0, 108);
    lv_obj_set_style_bg_color(list, c(0xF2F2F7), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 1, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    if (s_count == 0) {
        lv_obj_t *empty = make_text(list, "No wallpapers found", 0x8E8E93,
                                    &lv_font_montserrat_16);
        lv_obj_align(empty, LV_ALIGN_TOP_MID, 0, 32);
        return;
    }

    for (int i = 0; i < s_count; ++i) {
        lv_obj_t *row = lv_button_create(list);
        lv_obj_set_size(row, 240, 62);
        lv_obj_set_pos(row, 0, i * 63);
        lv_obj_set_style_radius(row, 0, 0);
        lv_obj_set_style_bg_color(row, c(0xFFFFFF), 0);
        lv_obj_set_style_bg_color(row, c(0xE5E5EA), LV_STATE_PRESSED);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_add_event_cb(row, on_wallpaper_row, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);

        if (s_is_folder[i]) {
            lv_obj_t *folder_icon = make_text(row, LV_SYMBOL_DIRECTORY, 0x007AFF,
                                              &lv_font_montserrat_20);
            lv_obj_set_width(folder_icon, 42);
            lv_obj_set_style_text_align(folder_icon, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_align(folder_icon, LV_ALIGN_LEFT_MID, 9, 0);
        } else if (s_thumb_ready[i]) {
            lv_image_dsc_t *d = &s_thumb_dsc[i];
            memset(d, 0, sizeof(*d));
            d->header.magic = LV_IMAGE_HEADER_MAGIC;
            d->header.cf = LV_COLOR_FORMAT_RGB565;
            d->header.w = THUMB_W;
            d->header.h = THUMB_H;
            d->header.stride = THUMB_W * 2u;
            d->data_size = THUMB_BYTES;
            d->data = s_thumb_pixels + (uint32_t)i * THUMB_BYTES;
            lv_obj_t *thumb = lv_image_create(row);
            lv_image_set_src(thumb, d);
            lv_obj_set_size(thumb, THUMB_W, THUMB_H);
            lv_obj_align(thumb, LV_ALIGN_LEFT_MID, 9, 0);
        } else {
            lv_obj_t *thumb = make_text(row,
                is_wallpaper_name(s_names[i]) ? LV_SYMBOL_IMAGE : LV_SYMBOL_WARNING,
                0x8E8E93, &lv_font_montserrat_16);
            lv_obj_set_size(thumb, 42, 58);
            lv_obj_align(thumb, LV_ALIGN_LEFT_MID, 9, 0);
        }
        lv_obj_t *name = make_text(row, s_names[i], 0x1C1C1E,
                                  &lv_font_montserrat_14);
        lv_obj_set_width(name, 158);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 60, 0);
        if (s_is_folder[i]) {
            lv_obj_t *arrow = make_text(row, LV_SYMBOL_RIGHT, 0x8E8E93,
                                        &lv_font_montserrat_14);
            lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -10, 0);
        }
    }
}

static void show_wallpaper_preview(void)
{
    lv_obj_clean(s_root_screen);
    s_message = NULL;
    s_apply_button = NULL;
    s_preview_ready = false;
    s_in_preview = true;
    s_zoom = 256u;
    s_pan_x = s_pan_y = 0;
    s_pinch_active = false;
    s_drag_active = false;
    s_gesture_label = NULL;
    s_readout_zoom = 0;
    s_readout_fingers = -1;
    s_rendered_zoom = 0;
    s_rendered_pan_x = s_rendered_pan_y = 0;
    lv_obj_set_style_bg_color(s_root_screen, c(0x000000), 0);
    lv_obj_set_style_bg_opa(s_root_screen, LV_OPA_COVER, 0);

    /* Load before creating preview widgets so the decoder gets the largest
     * available heap block. The list has already been cleaned above */
    char path[WALLPAPER_PATH_CAPACITY];
    make_wallpaper_path(s_selected, path);
    enum image_load_result result = is_wallpaper_name(s_names[s_selected]) ?
        load_image(path, false) : IMAGE_LOAD_UNSUPPORTED;

    s_image = lv_image_create(s_root_screen);
    lv_obj_set_size(s_image, SCREEN_W, SCREEN_H);
    lv_obj_set_pos(s_image, 0, 0);
    lv_obj_set_style_bg_color(s_image, c(0x000000), 0);
    lv_obj_set_style_bg_opa(s_image, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_image, 0, 0);
    lv_image_set_inner_align(s_image, LV_IMAGE_ALIGN_CENTER);
    lv_image_set_pivot(s_image, SCREEN_W / 2u, SCREEN_H / 2u);

    s_gesture_label = make_text(s_root_screen, "Zoom 100%   Fingers 0", 0xFFFFFF,
                                &lv_font_montserrat_14);
    lv_obj_set_style_bg_color(s_gesture_label, c(0x000000), 0);
    lv_obj_set_style_bg_opa(s_gesture_label, LV_OPA_50, 0);
    lv_obj_set_style_pad_hor(s_gesture_label, 8, 0);
    lv_obj_set_style_pad_ver(s_gesture_label, 4, 0);
    lv_obj_align(s_gesture_label, LV_ALIGN_TOP_MID, 0, 6);

    if (result == IMAGE_LOAD_OK) {
        if (!s_thumb_ready[s_selected]) make_thumbnail(s_selected);
        lv_obj_set_style_bg_opa(s_image, LV_OPA_TRANSP, 0);
        lv_obj_add_event_cb(s_image, on_draw_preview, LV_EVENT_DRAW_MAIN, NULL);
        s_preview_ready = true;
    } else {
        lv_obj_t *error = make_text(s_root_screen,
            result == IMAGE_LOAD_TOO_LARGE ? "This image is too large to open" :
            result == IMAGE_LOAD_NO_MEMORY ? "Not enough memory to open this image" :
            (s_png_width && s_png_decode_error) ? "PNG decode failed" :
            "This image format is not supported",
            0xFFFFFF, &lv_font_montserrat_14);
        lv_obj_set_width(error, 216);
        lv_obj_set_style_text_align(error, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(error, LV_ALIGN_CENTER, 0, 0);
        if (s_png_width && s_png_decode_error && result != IMAGE_LOAD_TOO_LARGE) {
            lv_label_set_text_fmt(error, "PNG decode failed (%u)",
                                  (unsigned)s_png_decode_error);
        }
        if (result == IMAGE_LOAD_TOO_LARGE && s_png_width) {
            lv_obj_t *memory = lv_label_create(s_root_screen);
            lv_obj_set_style_text_color(memory, c(0xFFFFFF), 0);
            lv_obj_set_style_text_font(memory, &lv_font_montserrat_14, 0);
            lv_obj_set_width(memory, 230);
            lv_obj_set_style_text_align(memory, LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_text_fmt(memory, "%dx%d px; chunks %s; reject %d\nNeed %d.%d MB / %d.%d MB block\nFree %d.%d MB / %d.%d MB block",
                (int)s_png_width, (int)s_png_height, s_png_idat_joined ? "joined" : "split",
                (int)s_png_reject_reason,
                (int)(s_mem_need / 1048576u), (int)((s_mem_need / 104858u) % 10u),
                (int)(s_mem_largest_need / 1048576u), (int)((s_mem_largest_need / 104858u) % 10u),
                (int)(s_mem_free / 1048576u), (int)((s_mem_free / 104858u) % 10u),
                (int)(s_mem_largest / 1048576u), (int)((s_mem_largest / 104858u) % 10u));
            lv_obj_align(memory, LV_ALIGN_CENTER, 0, 56);
        }
    }

    lv_obj_t *bar = lv_obj_create(s_root_screen);
    lv_obj_set_size(bar, 240, 58);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(bar, c(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(bar, (lv_opa_t)191, 0); /* 75% */
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *cancel = lv_button_create(bar);
    lv_obj_set_size(cancel, 104, 42);
    lv_obj_align(cancel, LV_ALIGN_LEFT_MID, 8, 0);
    style_button(cancel, false);
    lv_obj_add_event_cb(cancel, on_cancel_preview, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cancel_label = make_text(cancel, "Cancel", 0x007AFF,
                                       &lv_font_montserrat_16);
    lv_obj_center(cancel_label);

    s_apply_button = lv_button_create(bar);
    lv_obj_set_size(s_apply_button, 104, 42);
    lv_obj_align(s_apply_button, LV_ALIGN_RIGHT_MID, -8, 0);
    style_button(s_apply_button, true);
    lv_obj_add_event_cb(s_apply_button, on_apply_preview, LV_EVENT_CLICKED, NULL);
    lv_obj_t *apply_label = make_text(s_apply_button, "Apply", 0xFFFFFF,
                                      &lv_font_montserrat_16);
    lv_obj_center(apply_label);
    set_apply_enabled(s_preview_ready);
}

HB_APP_ENTRY(payload_entry)
{
    hb_trace_init();
    themer_v4_ensure_resident();
    hb_lv_set_frame_cb(on_preview_frame);
    migrate_settings_files();
    (void)ensure_default_device_color();
    (void)select_wallpaper_targets();
    hb_trace_log("WPSET   ", (uint32_t)s_settings_wallpaper,
                 (uint32_t)s_default_device_color);
    if (hb_fs_exists(PERSISTED_BMH_FILE) && !retarget_saved_wallpaper())
        set_message("Saved wallpaper could not be restored to the active color");
    restore_folder();
    scan_wallpapers();
    s_root_screen = lv_screen_active();
    show_home();
}

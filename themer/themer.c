/* Themer
 * Version 5.1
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

#undef LV_USE_LODEPNG
#define LV_USE_LODEPNG 1
#define LODEPNG_NO_COMPILE_ALLOCATORS
#include "../build-support/lvgl/src/libs/lodepng/lodepng.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

extern const lv_image_dsc_t themer_zanuzoss_icon;
extern const lv_image_dsc_t themer_zanuzoss_text;
extern const lv_font_t lv_font_montserrat_12;
extern void themer_v4_ensure_resident(void);
extern void themer_icons_open(lv_obj_t *screen, void (*return_home)(void));

#define WALLPAPER_DIR       "/Data/Themer/Wallpapers"
#define SETTINGS_DIR        "/Data/Themer/Settings"
#define SELECTION_FILE      SETTINGS_DIR "/selection.txt"
#define FOLDER_FILE         SETTINGS_DIR "/folder.txt"
#define FIT_FILE            SETTINGS_DIR "/fit.txt"
#define PERSISTED_BMH_FILE  "/Data/Themer/applied.bmh"
#define DEFAULT_DEVCOLOR_FILE SETTINGS_DIR "/device_default_color.txt"
#define DEVCOLOR_FILE       "/Library/devcolor"
#define MAX_WALLPAPERS      32
#define NAME_CAPACITY       96
#define FOLDER_PATH_CAPACITY 128
#define WALLPAPER_PATH_CAPACITY 280
#define MAX_IMAGE_FILE_BYTES (8u * 1024u * 1024u)
#define MAX_SOURCE_PIXELS   (16u * 1024u * 1024u)
#define SCREEN_W            240u
#define SCREEN_H            432u
#define SOURCE_CANVAS_W     768u /* 16:9 at screen height for horizontal crop/pan */
#define SOURCE_CANVAS_H     SCREEN_H
#define PIXEL_COUNT         (SCREEN_W * SCREEN_H)
#define PREVIEW_BYTES       (PIXEL_COUNT * 4u)
#define SOURCE_CANVAS_BYTES (SOURCE_CANVAS_W * SOURCE_CANVAS_H * 4u)
#define PREVIEW_W           108u
#define PREVIEW_H           194u
#define PREVIEW_IMAGE_BYTES (PREVIEW_W * PREVIEW_H * 4u)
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
/* Shared by the icon preview while the wallpaper screen is inactive. Keep
 * these in the executable image: the resident's auxiliary heap block can be
 * recycled while saved wallpaper cache buffers are being restored */
uint8_t s_pixels[PREVIEW_BYTES] __attribute__((aligned(4)));
uint8_t s_source_pixels[SOURCE_CANVAS_BYTES] __attribute__((aligned(4)));
static bool s_render_buffers_ready;
static uint32_t s_source_w = SCREEN_W, s_source_h = SCREEN_H;
static uint8_t s_thumb_pixels[MAX_WALLPAPERS][THUMB_BYTES] __attribute__((aligned(4)));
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
static int16_t s_png_x_first[8192], s_png_x_last[8192];
static int16_t s_png_y_first[8192], s_png_y_last[8192];
static lv_obj_t *s_gesture_label;
static uint32_t s_readout_zoom;
static int s_readout_fingers = -1;
static uint32_t s_rendered_zoom;
static int32_t s_rendered_pan_x, s_rendered_pan_y;
static lv_image_dsc_t s_image_dsc;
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

static bool is_supported_name(const char *name)
{
    return ascii_ends_with(name, ".bmp") || ascii_ends_with(name, ".png");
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

static void put_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

/* Collapse consecutive IDAT chunks in the already allocated input buffer.
 * This preserves image bytes and CRC while avoiding LodePNG's extra compressed
 * data copy, which otherwise costs almost 1 MB on the Nano */
static bool png_coalesce_idat(uint8_t *file, uint32_t *size)
{
    uint32_t pos = 8u, count = 0, total = 0, last_end = 0;
    uint32_t first = 0;
    while (pos <= *size && *size - pos >= 12u) {
        uint32_t chunk_size = be32(file + pos);
        if (chunk_size > *size - pos - 12u) return false;
        if (memcmp(file + pos + 4u, "IDAT", 4u) == 0) {
            if (count && pos != last_end) return false;
            if (!count) first = pos;
            if (total > UINT32_MAX - chunk_size) return false;
            ++count;
            total += chunk_size;
            last_end = pos + chunk_size + 12u;
        }
        if (memcmp(file + pos + 4u, "IEND", 4u) == 0) break;
        pos += chunk_size + 12u;
    }
    if (count == 0u) return false;
    if (count == 1u) return true;

    uint32_t dst = first + 8u;
    pos = first;
    while (pos < last_end) {
        uint32_t chunk_size = be32(file + pos);
        if (memcmp(file + pos + 4u, "IDAT", 4u) != 0) break;
        memmove(file + dst, file + pos + 8u, chunk_size);
        dst += chunk_size;
        pos += chunk_size + 12u;
    }
    uint32_t tail_dst = first + total + 12u;
    memmove(file + tail_dst, file + last_end, *size - last_end);
    put_be32(file + first, total);
    memcpy(file + first + 4u, "IDAT", 4u);
    put_be32(file + first + 8u + total,
             lodepng_crc32(file + first + 4u, (size_t)total + 4u));
    *size -= (count - 1u) * 12u;
    return true;
}

typedef struct {
    unsigned color_type;
    unsigned bitdepth;
    unsigned palette_count;
    unsigned key_defined;
    unsigned key_r, key_g, key_b;
    unsigned char palette[1024];
} themer_png_mode_t;
void themer_lodepng_raw_pixel(const unsigned char *pixels, size_t index,
                              const themer_png_mode_t *source,
                              unsigned char rgba[4]);
typedef void (*themer_png_row_callback)(const unsigned char *row, unsigned row_index,
                                        unsigned width, unsigned x_start,
                                        unsigned y_start, unsigned x_step,
                                        unsigned y_step, const themer_png_mode_t *mode,
                                        void *context);
unsigned themer_lodepng_decode_rows(const unsigned char *input, size_t input_size,
                                    themer_png_mode_t *mode,
                                    themer_png_row_callback callback, void *context);
void lodepng_free(void *ptr);

typedef struct {
    uint32_t src_w, src_h;
    uint32_t crop_x, crop_y, crop_w, crop_h;
    uint32_t out_w, out_h;
    uint8_t previous[SOURCE_CANVAS_W * 4u];
    bool previous_valid;
} png_resize_state_t;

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

static void png_make_axis_map(uint32_t source_size, uint32_t crop_start,
                              uint32_t crop_size, uint32_t target_size,
                              int16_t *first, int16_t *last)
{
    for (uint32_t i = 0; i < source_size; ++i) first[i] = last[i] = -1;
    for (uint32_t target = 0; target < target_size; ++target) {
        uint32_t source = crop_start + (uint32_t)((uint64_t)target * crop_size / target_size);
        if (source >= source_size) source = source_size - 1u;
        if (first[source] < 0) first[source] = (int16_t)target;
        last[source] = (int16_t)target;
    }
}

static void png_resize_row(const unsigned char *row, unsigned row_index,
                           unsigned width, unsigned x_start, unsigned y_start,
                           unsigned x_step, unsigned y_step,
                           const themer_png_mode_t *mode, void *context)
{
    png_resize_state_t *state = (png_resize_state_t *)context;
    if (!state || y_start >= state->src_h) return;
    if (x_step != 1u || y_step != 1u) {
        int16_t dy0 = s_png_y_first[y_start], dy1 = s_png_y_last[y_start];
        if (dy0 < 0 || dy1 < dy0) return;
        for (uint32_t i = 0; i < width; ++i) {
            uint32_t sx = x_start + i * x_step;
            if (sx >= state->src_w) continue;
            int16_t dx0 = s_png_x_first[sx], dx1 = s_png_x_last[sx];
            if (dx0 < 0 || dx1 < dx0) continue;
            uint8_t rgba[4];
            themer_lodepng_raw_pixel(row, i, mode, rgba);
            uint8_t b = (uint8_t)((rgba[2] * rgba[3] + 127u) / 255u);
            uint8_t g = (uint8_t)((rgba[1] * rgba[3] + 127u) / 255u);
            uint8_t r = (uint8_t)((rgba[0] * rgba[3] + 127u) / 255u);
            for (int32_t dy = dy0; dy <= dy1; ++dy) {
                for (int32_t dx = dx0; dx <= dx1; ++dx) {
                    uint8_t *out = s_source_pixels +
                        ((size_t)dy * SOURCE_CANVAS_W + (uint32_t)dx) * 4u;
                    out[0] = b; out[1] = g; out[2] = r;
                }
            }
        }
        return;
    }
    if (width != state->src_w || y_start != row_index || y_start >= state->src_h) return;
    uint8_t current[SOURCE_CANVAS_W * 4u];
    for (uint32_t x = 0; x < state->out_w; ++x) {
        int64_t sx_fp = ((int64_t)state->crop_x << 16) +
            (int64_t)((((uint64_t)(2u * x + 1u) * state->crop_w) << 15) /
                      state->out_w) - 32768;
        if (sx_fp < 0) sx_fp = 0;
        uint32_t sx0 = (uint32_t)(sx_fp >> 16);
        if (sx0 >= state->src_w) sx0 = state->src_w - 1u;
        uint32_t sx1 = sx0 + 1u < state->src_w ? sx0 + 1u : sx0;
        uint32_t fx = (uint32_t)sx_fp & 0xffffu;
        uint8_t p0[4], p1[4];
        themer_lodepng_raw_pixel(row, sx0, mode, p0);
        themer_lodepng_raw_pixel(row, sx1, mode, p1);
        for (uint32_t c = 0; c < 4u; ++c)
            current[x * 4u + c] = (uint8_t)((p0[c] * (65536u - fx) + p1[c] * fx) >> 16);
    }
    for (uint32_t y = 0; y < state->out_h; ++y) {
        int64_t sy_fp = ((int64_t)state->crop_y << 16) +
            (int64_t)((((uint64_t)(2u * y + 1u) * state->crop_h) << 15) /
                      state->out_h) - 32768;
        if (sy_fp < 0) sy_fp = 0;
        uint32_t sy0 = (uint32_t)(sy_fp >> 16);
        if (sy0 >= state->src_h) sy0 = state->src_h - 1u;
        uint32_t sy1 = sy0 + 1u < state->src_h ? sy0 + 1u : sy0;
        if (sy1 != row_index) continue;
        uint32_t fy = (uint32_t)sy_fp & 0xffffu;
        for (uint32_t x = 0; x < state->out_w; ++x) {
            const uint8_t *top = sy0 == row_index || !state->previous_valid ?
                current + x * 4u : state->previous + x * 4u;
            const uint8_t *bottom = current + x * 4u;
            uint32_t c[4];
            for (uint32_t k = 0; k < 4u; ++k)
                c[k] = (top[k] * (65536u - fy) + bottom[k] * fy) >> 16;
            uint8_t *out = s_source_pixels +
                ((size_t)y * SOURCE_CANVAS_W + x) * 4u;
            out[0] = (uint8_t)((c[2] * c[3] + 127u) / 255u);
            out[1] = (uint8_t)((c[1] * c[3] + 127u) / 255u);
            out[2] = (uint8_t)((c[0] * c[3] + 127u) / 255u);
        }
    }
    memcpy(state->previous, current, sizeof(current));
    state->previous_valid = true;
}

static void resample_truecolor(const uint8_t *rgba, uint32_t src_w, uint32_t src_h,
                               uint32_t channels)
{
    uint32_t crop_x, crop_y, crop_w, crop_h, out_w, out_h;
    cover_source_rect(src_w, src_h, &crop_x, &crop_y, &crop_w, &crop_h,
                      &out_w, &out_h);
    s_source_w = out_w;
    s_source_h = out_h;

    for (uint32_t y = 0; y < out_h; ++y) {
        int64_t sy_fp = ((int64_t)crop_y << 16) +
            (int64_t)((((uint64_t)(2u * y + 1u) * crop_h) << 15) / out_h) - 32768;
        if (sy_fp < 0) sy_fp = 0;
        uint32_t sy0 = (uint32_t)(sy_fp >> 16);
        if (sy0 >= src_h) sy0 = src_h - 1u;
        uint32_t sy1 = sy0 + 1u < src_h ? sy0 + 1u : sy0;
        uint32_t fy = (uint32_t)sy_fp & 0xffffu;
        for (uint32_t x = 0; x < out_w; ++x) {
            int64_t sx_fp = ((int64_t)crop_x << 16) +
                (int64_t)((((uint64_t)(2u * x + 1u) * crop_w) << 15) / out_w) - 32768;
            if (sx_fp < 0) sx_fp = 0;
            uint32_t sx0 = (uint32_t)(sx_fp >> 16);
            if (sx0 >= src_w) sx0 = src_w - 1u;
            uint32_t sx1 = sx0 + 1u < src_w ? sx0 + 1u : sx0;
            uint32_t fx = (uint32_t)sx_fp & 0xffffu;
            const uint8_t *p00 = rgba + ((size_t)sy0 * src_w + sx0) * channels;
            const uint8_t *p10 = rgba + ((size_t)sy0 * src_w + sx1) * channels;
            const uint8_t *p01 = rgba + ((size_t)sy1 * src_w + sx0) * channels;
            const uint8_t *p11 = rgba + ((size_t)sy1 * src_w + sx1) * channels;
            uint32_t c[4];
            for (uint32_t k = 0; k < 3u; ++k) {
                uint32_t top = (p00[k] * (65536u - fx) + p10[k] * fx) >> 16;
                uint32_t bot = (p01[k] * (65536u - fx) + p11[k] * fx) >> 16;
                c[k] = (top * (65536u - fy) + bot * fy) >> 16;
            }
            uint32_t alpha = 255u;
            if (channels == 4u) {
                uint32_t a0 = (p00[3] * (65536u - fx) + p10[3] * fx) >> 16;
                uint32_t a1 = (p01[3] * (65536u - fx) + p11[3] * fx) >> 16;
                alpha = (a0 * (65536u - fy) + a1 * fy) >> 16;
            }
            uint8_t *out = s_source_pixels + (y * SOURCE_CANVAS_W + x) * 4u;
            out[0] = (uint8_t)((c[2] * alpha + 127u) / 255u); /* B */
            out[1] = (uint8_t)((c[1] * alpha + 127u) / 255u); /* G */
            out[2] = (uint8_t)((c[0] * alpha + 127u) / 255u); /* R */
        }
    }
}

static enum image_load_result load_source_rgba(const char *path,
                                                uint8_t **out_rgba,
                                                uint32_t *out_w,
                                                uint32_t *out_h,
                                                bool *lodepng_owned,
                                                lv_draw_buf_t **png_owner,
                                                bool *pixels_ready)
{
    uint32_t file_size = hb_fs_size(path);
    *out_rgba = NULL;
    *lodepng_owned = false;
    *png_owner = NULL;
    *pixels_ready = false;
    if (file_size < 54u || file_size > MAX_IMAGE_FILE_BYTES)
        return IMAGE_LOAD_UNSUPPORTED;
    uint8_t *file = (uint8_t *)hb_os_alloc(file_size);
    if (!file) return IMAGE_LOAD_NO_MEMORY;
    if (hb_fs_read_chunked(path, file, file_size) != file_size) {
        hb_os_free(file);
        return IMAGE_LOAD_UNSUPPORTED;
    }

    uint32_t width, height;
    uint64_t pixel_count;
    if (file_size >= 33u && file[0] == 0x89u && file[1] == 'P' &&
        file[2] == 'N' && file[3] == 'G' && file[4] == 0x0du &&
        file[5] == 0x0au && file[6] == 0x1au && file[7] == 0x0au &&
        memcmp(file + 12u, "IHDR", 4u) == 0) {
        width = be32(file + 16u);
        height = be32(file + 20u);
        s_png_width = width;
        s_png_height = height;
        s_png_decode_error = 0;
        pixel_count = (uint64_t)width * height;
        uint32_t channels = file[25] == 0u ? 1u : file[25] == 2u ? 3u :
                            file[25] == 3u ? 1u : file[25] == 4u ? 2u :
                            file[25] == 6u ? 4u : 4u;
        uint64_t raw_row_bytes = ((uint64_t)width * channels * file[24] + 7u) / 8u;
        bool low_memory_raw = file[28] <= 1u;
        uint64_t pixel_limit = MAX_SOURCE_PIXELS;
        bool idat_coalesced = png_coalesce_idat(file, &file_size);
        s_png_idat_joined = idat_coalesced;
        uint64_t idat_copy_bytes = idat_coalesced ? 0u : file_size;
        uint64_t decode_bytes = low_memory_raw ? raw_row_bytes * 2u + 131072u :
            pixel_count * ((uint64_t)((channels * file[24] + 7u) / 8u) + 4u);
        uint64_t need = idat_copy_bytes + decode_bytes + 262144u;
        uint64_t decode_block = low_memory_raw ? raw_row_bytes + 16384u : pixel_count * 4u;
        /* The file buffer is already allocated when heap_largest is sampled.
         * Streaming decode needs row sized buffers, not another contiguous
         * block the size of the input file */
        uint64_t largest_needed = decode_block + 4096u;
        s_mem_free = hb_os_heap_free();
        s_mem_largest = hb_os_heap_largest();
        s_mem_need = need > UINT32_MAX ? UINT32_MAX : (uint32_t)need;
        s_mem_largest_need = largest_needed > UINT32_MAX ? UINT32_MAX : (uint32_t)largest_needed;
        s_png_reject_reason = 0;
        if (!width || !height || width > 8192u || height > 8192u)
            s_png_reject_reason |= 1u;
        if (pixel_count > pixel_limit) s_png_reject_reason |= 2u;
        if (s_mem_free < need) s_png_reject_reason |= 4u;
        if (s_mem_largest < largest_needed) s_png_reject_reason |= 8u;
        if (s_png_reject_reason) {
            hb_os_free(file);
            return IMAGE_LOAD_TOO_LARGE;
        }
        unsigned png_w = 0, png_h = 0;
        unsigned char *decoded = NULL;
        if (low_memory_raw) {
            themer_png_mode_t mode;
            png_resize_state_t resize;
            memset(&resize, 0, sizeof(resize));
            resize.src_w = width;
            resize.src_h = height;
            cover_source_rect(width, height, &resize.crop_x, &resize.crop_y,
                              &resize.crop_w, &resize.crop_h,
                              &resize.out_w, &resize.out_h);
            s_source_w = resize.out_w;
            s_source_h = resize.out_h;
            if (file[28] == 1u) {
                png_make_axis_map(width, resize.crop_x, resize.crop_w, resize.out_w,
                                  s_png_x_first, s_png_x_last);
                png_make_axis_map(height, resize.crop_y, resize.crop_h, resize.out_h,
                                  s_png_y_first, s_png_y_last);
            }
            memset(s_source_pixels, 0, SOURCE_CANVAS_BYTES);
            unsigned error = themer_lodepng_decode_rows(file, file_size, &mode,
                png_resize_row, &resize);
            hb_os_free(file);
            s_png_decode_error = error;
            if (error == 83u) return IMAGE_LOAD_NO_MEMORY;
            if (error) return IMAGE_LOAD_UNSUPPORTED;
            *out_w = width;
            *out_h = height;
            *pixels_ready = true;
            return IMAGE_LOAD_OK;
        }
        unsigned error = lodepng_decode32(&decoded, &png_w, &png_h, file, file_size);
        hb_os_free(file);
        if (error || !decoded || png_w != width || png_h != height) {
                if (decoded) lodepng_free(decoded);
            return IMAGE_LOAD_UNSUPPORTED;
        }
        /* This LVGL fork returns an owned draw buffer, not a raw pixel pointer */
        *png_owner = (lv_draw_buf_t *)decoded;
        *out_rgba = (uint8_t *)(*png_owner)->data;
        *out_w = width;
        *out_h = height;
        *lodepng_owned = true;
        return IMAGE_LOAD_OK;
    }

    if (file[0] != 'B' || file[1] != 'M') {
        hb_os_free(file);
        return IMAGE_LOAD_UNSUPPORTED;
    }
    uint32_t pixel_offset = le32(file + 10u);
    uint32_t dib_size = le32(file + 14u);
    if (dib_size < 40u || dib_size > file_size - 14u) {
        hb_os_free(file);
        return IMAGE_LOAD_UNSUPPORTED;
    }
    int32_t signed_w = (int32_t)le32(file + 18u);
    int32_t signed_h = (int32_t)le32(file + 22u);
    uint16_t planes = le16(file + 26u);
    uint16_t bpp = le16(file + 28u);
    uint32_t compression = le32(file + 30u);
    if (signed_w <= 0 || signed_h == 0 || signed_h == INT32_MIN ||
        planes != 1u || (bpp != 24u && bpp != 32u) || compression != 0u) {
        hb_os_free(file);
        return IMAGE_LOAD_UNSUPPORTED;
    }
    width = (uint32_t)signed_w;
    height = (uint32_t)(signed_h < 0 ? -signed_h : signed_h);
    pixel_count = (uint64_t)width * height;
    if (width > 8192u || height > 8192u || pixel_count > MAX_SOURCE_PIXELS) {
        hb_os_free(file);
        return IMAGE_LOAD_TOO_LARGE;
    }
    uint32_t bytes_per_pixel = bpp / 8u;
    uint32_t row_stride = (width * bytes_per_pixel + 3u) & ~3u;
    uint64_t image_bytes = (uint64_t)row_stride * height;
    if (pixel_offset > file_size || image_bytes > file_size - pixel_offset) {
        hb_os_free(file);
        return IMAGE_LOAD_UNSUPPORTED;
    }
    if (hb_os_heap_free() < pixel_count * 4u + BMH_TOTAL_BYTES + 262144u) {
        hb_os_free(file);
        return IMAGE_LOAD_TOO_LARGE;
    }
    uint8_t *rgba = (uint8_t *)hb_os_alloc((uint32_t)(pixel_count * 4u));
    if (!rgba) {
        hb_os_free(file);
        return IMAGE_LOAD_NO_MEMORY;
    }
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t src_y = signed_h > 0 ? height - 1u - y : y;
        const uint8_t *src = file + pixel_offset + src_y * row_stride;
        uint8_t *dst = rgba + (size_t)y * width * 4u;
        for (uint32_t x = 0; x < width; ++x) {
            dst[x * 4u + 0u] = src[x * bytes_per_pixel + 2u]; /* R */
            dst[x * 4u + 1u] = src[x * bytes_per_pixel + 1u]; /* G */
            dst[x * 4u + 2u] = src[x * bytes_per_pixel + 0u]; /* B */
            dst[x * 4u + 3u] = 0xffu;
        }
    }
    hb_os_free(file);
    *out_rgba = rgba;
    *out_w = width;
    *out_h = height;
    return IMAGE_LOAD_OK;
}

static enum image_load_result load_image_pixels(const char *path)
{
    uint8_t *rgba = NULL;
    uint32_t width = 0, height = 0;
    bool lodepng_owned = false;
    bool pixels_ready = false;
    lv_draw_buf_t *png_owner = NULL;
    enum image_load_result result =
        load_source_rgba(path, &rgba, &width, &height, &lodepng_owned,
                         &png_owner, &pixels_ready);
    if (result != IMAGE_LOAD_OK) return result;
    if (!pixels_ready) {
        resample_truecolor(rgba, width, height, 4u);
    }
    if (lodepng_owned) lv_draw_buf_destroy(png_owner);
    else hb_os_free(rgba);
    return IMAGE_LOAD_OK;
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

static void make_thumbnail(int index)
{
    if (index < 0 || index >= s_count || !is_supported_name(s_names[index])) return;
    uint32_t center_x = s_source_w > SCREEN_W ? (s_source_w - SCREEN_W) / 2u : 0u;
    uint32_t center_y = s_source_h > SCREEN_H ? (s_source_h - SCREEN_H) / 2u : 0u;
    for (uint32_t y = 0; y < THUMB_H; ++y) {
        uint32_t sy = center_y + y * SCREEN_H / THUMB_H;
        for (uint32_t x = 0; x < THUMB_W; ++x) {
            uint32_t sx = center_x + x * SCREEN_W / THUMB_W;
            const uint8_t *p = s_source_pixels + (sy * SOURCE_CANVAS_W + sx) * 4u;
            uint16_t r = (uint16_t)(p[2] >> 3);
            uint16_t g = (uint16_t)(p[1] >> 2);
            uint16_t b = (uint16_t)(p[0] >> 3);
            ((uint16_t *)s_thumb_pixels[index])[y * THUMB_W + x] =
                (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
    lv_image_dsc_t *d = &s_thumb_dsc[index];
    memset(d, 0, sizeof(*d));
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565;
    d->header.w = THUMB_W;
    d->header.h = THUMB_H;
    d->header.stride = THUMB_W * 2u;
    d->data_size = THUMB_BYTES;
    d->data = s_thumb_pixels[index];
    s_thumb_ready[index] = true;
}

static void crop_source_for_apply(void)
{
    if (s_zoom == 256u && s_pan_x == 0 && s_pan_y == 0 &&
        s_source_w == SCREEN_W && s_source_h == SCREEN_H) {
        for (uint32_t y = 0; y < SCREEN_H; ++y)
            memcpy(s_pixels + y * SCREEN_W * 4u,
                   s_source_pixels + y * SOURCE_CANVAS_W * 4u,
                   SCREEN_W * 4u);
        return;
    }
    uint64_t crop_w = ((uint64_t)SCREEN_W << 16) * 256u / s_zoom;
    uint64_t crop_h = ((uint64_t)SCREEN_H << 16) * 256u / s_zoom;
    int64_t center_x = ((int64_t)s_source_w << 15) -
                       (((int64_t)s_pan_x << 16) * 256 / s_zoom);
    int64_t center_y = ((int64_t)s_source_h << 15) -
                       (((int64_t)s_pan_y << 16) * 256 / s_zoom);
    int64_t left = center_x - (int64_t)(crop_w / 2u);
    int64_t top = center_y - (int64_t)(crop_h / 2u);

    uint64_t step_x = crop_w / SCREEN_W;
    uint64_t step_y = crop_h / SCREEN_H;
    int64_t row_fp = top + (int64_t)(step_y / 2u);
    for (uint32_t y = 0; y < SCREEN_H; ++y, row_fp += (int64_t)step_y) {
        int64_t sy = row_fp >> 16;
        int y_valid = sy >= 0 && sy < (int64_t)s_source_h;
        int64_t col_fp = left + (int64_t)(step_x / 2u);
        for (uint32_t x = 0; x < SCREEN_W; ++x) {
            int64_t sx = col_fp >> 16;
            uint8_t *dst = s_pixels + (y * SCREEN_W + x) * 4u;
            if (y_valid && sx >= 0 && sx < (int64_t)s_source_w) {
                const uint8_t *src = s_source_pixels + ((uint32_t)sy * SOURCE_CANVAS_W +
                                                        (uint32_t)sx) * 4u;
                dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = 0xffu;
            } else {
                dst[0] = dst[1] = dst[2] = 0;
                dst[3] = 0xffu;
            }
            col_fp += (int64_t)step_x;
        }
    }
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
    for (uint32_t i = 0; i < PIXEL_COUNT; ++i) {
        uint32_t r = s_pixels[i * 4u + 2u];
        uint32_t g = s_pixels[i * 4u + 1u];
        uint32_t b = s_pixels[i * 4u + 0u];
        uint32_t x = i % SCREEN_W;
        uint32_t y = i / SCREEN_W;
        /* Reuse the preceding row's dither phase at the very bottom. The
         * Bayer matrix's next phase can turn a smooth gradient into a thin
         * high contrast color seam on the persisted wallpaper's last row */
        uint32_t dither_y = y == SCREEN_H - 1u ? y - 1u : y;
        uint32_t threshold = bayer4x4[(dither_y & 3u) * 4u + (x & 3u)];
        uint32_t r5 = quantize_dithered(r, 5u, threshold);
        uint32_t g6 = quantize_dithered(g, 6u, threshold);
        uint32_t b5 = quantize_dithered(b, 5u, threshold);
        indices[i] = (uint8_t)((r5 * 7u + g6) * 6u + b5);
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
    crop_source_for_apply();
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

static void make_header(lv_obj_t *screen, const char *title, bool back,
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
}

static void show_home(void);
static void show_wallpaper_list(void);
static void show_wallpaper_preview(void);
static void show_color_picker(void);
static void crop_source_for_apply(void);
static void save_current_folder(void);

static void on_home_icons(lv_event_t *event)
{
    (void)event;
    if (!s_render_buffers_ready) return;
    themer_icons_open(s_root_screen, show_home);
}

static void on_home_wallpapers(lv_event_t *event)
{
    (void)event;
    if (!s_render_buffers_ready) return;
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
    /* Keep the display image at native size. LVGL's software image scaling
     * expands a fullscreen buffer and stalls the Nano; crop into the existing
     * 240x432 buffer instead, then let the normal unscaled blit draw it */
    crop_source_for_apply();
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
    lv_obj_set_style_bg_color(s_root_screen, c(0xF2F2F7), 0);
    lv_obj_set_style_bg_opa(s_root_screen, LV_OPA_COVER, 0);
    make_header(s_root_screen, "Themer", false, NULL);

    lv_obj_t *button = lv_button_create(s_root_screen);
    lv_obj_set_size(button, 216, 58);
    lv_obj_align(button, LV_ALIGN_CENTER, 0, -116);
    style_button(button, false);
    lv_obj_add_event_cb(button, on_home_wallpapers, LV_EVENT_CLICKED, NULL);
    if (!s_render_buffers_ready) lv_obj_add_state(button, LV_STATE_DISABLED);
    lv_obj_t *icon = make_text(button, LV_SYMBOL_IMAGE, 0x007AFF, &lv_font_montserrat_20);
    lv_obj_set_size(icon, 24, 24);
    lv_obj_set_style_text_align(icon, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 4, 0);
    lv_obj_t *label = make_text(button, "Wallpapers", 0x007AFF, &lv_font_montserrat_16);
    lv_obj_align(label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *chevron = make_text(button, LV_SYMBOL_RIGHT, 0x8E8E93, &lv_font_montserrat_14);
    lv_obj_align(chevron, LV_ALIGN_RIGHT_MID, -4, 0);

    lv_obj_t *color_button = lv_button_create(s_root_screen);
    lv_obj_set_size(color_button, 216, 58);
    lv_obj_align(color_button, LV_ALIGN_CENTER, 0, 76);
    style_button(color_button, false);
    lv_obj_add_event_cb(color_button, on_home_colors, LV_EVENT_CLICKED, NULL);
    lv_obj_t *color_icon = make_text(color_button, LV_SYMBOL_TINT, 0x007AFF,
                                     &lv_font_montserrat_20);
    lv_obj_set_size(color_icon, 24, 24);
    lv_obj_set_style_text_align(color_icon, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(color_icon, LV_ALIGN_LEFT_MID, 4, 0);
    lv_obj_t *color_label = make_text(color_button, "System Color", 0x007AFF,
                                      &lv_font_montserrat_16);
    lv_obj_align(color_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *color_chevron = make_text(color_button, LV_SYMBOL_RIGHT, 0x8E8E93,
                                        &lv_font_montserrat_14);
    lv_obj_align(color_chevron, LV_ALIGN_RIGHT_MID, -4, 0);

    lv_obj_t *icons_button = lv_button_create(s_root_screen);
    lv_obj_set_size(icons_button, 216, 58);
    lv_obj_align(icons_button, LV_ALIGN_CENTER, 0, -20);
    style_button(icons_button, false);
    lv_obj_add_event_cb(icons_button, on_home_icons, LV_EVENT_CLICKED, NULL);
    if (!s_render_buffers_ready) lv_obj_add_state(icons_button, LV_STATE_DISABLED);
    lv_obj_t *icons_icon = make_text(icons_button, LV_SYMBOL_LIST, 0x007AFF,
                                     &lv_font_montserrat_20);
    lv_obj_set_size(icons_icon, 24, 24);
    lv_obj_set_style_text_align(icons_icon, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(icons_icon, LV_ALIGN_LEFT_MID, 4, 0);
    lv_obj_t *icons_label = make_text(icons_button, "App Icons", 0x007AFF,
                                     &lv_font_montserrat_16);
    lv_obj_align(icons_label, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *icons_chevron = make_text(icons_button, LV_SYMBOL_RIGHT, 0x8E8E93,
                                        &lv_font_montserrat_14);
    lv_obj_align(icons_chevron, LV_ALIGN_RIGHT_MID, -4, 0);

    lv_obj_t *version = make_text(s_root_screen, "Version 5.1", 0x636366,
                                  &lv_font_montserrat_14);
    lv_obj_set_width(version, 240);
    lv_obj_set_style_text_align(version, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(version, LV_ALIGN_TOP_MID, 0, 338);
    lv_obj_t *brand_icon = lv_image_create(s_root_screen);
    /* If you're planning to contribute to this project,
     * as for now there's no way to credit other contributors
     * I need to add a credit section right here for other people
     * instead of only using my logo
     *
     * or if you want to, you can create the credit section here by itself :) */
    lv_image_set_src(brand_icon, &themer_zanuzoss_icon);
    lv_obj_set_size(brand_icon, 38, 38);
    lv_obj_set_pos(brand_icon, 30, 368);

    lv_obj_t *brand_text = lv_image_create(s_root_screen);
    lv_image_set_src(brand_text, &themer_zanuzoss_text);
    lv_obj_set_size(brand_text, 132, 24);
    lv_obj_set_pos(brand_text, 78, 375);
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
     * as the Wallpapers list appears. These compact previews are then cached
     * for the rest of the app session */
    for (int i = 0; i < s_count; ++i) {
        if (s_thumb_ready[i] || !is_supported_name(s_names[i])) continue;
        char path[WALLPAPER_PATH_CAPACITY];
        make_wallpaper_path(i, path);
        if (load_image_pixels(path) == IMAGE_LOAD_OK) make_thumbnail(i);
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
            lv_obj_t *thumb = lv_image_create(row);
            lv_image_set_src(thumb, &s_thumb_dsc[i]);
            lv_obj_set_size(thumb, THUMB_W, THUMB_H);
            lv_obj_align(thumb, LV_ALIGN_LEFT_MID, 9, 0);
        } else {
            lv_obj_t *thumb = make_text(row,
                is_supported_name(s_names[i]) ? LV_SYMBOL_IMAGE : LV_SYMBOL_WARNING,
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
    enum image_load_result result = is_supported_name(s_names[s_selected]) ?
        load_image_pixels(path) : IMAGE_LOAD_UNSUPPORTED;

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
        make_thumbnail(s_selected);
        memset(&s_image_dsc, 0, sizeof(s_image_dsc));
        s_image_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_image_dsc.header.cf = LV_COLOR_FORMAT_XRGB8888;
        s_image_dsc.header.w = SCREEN_W;
        s_image_dsc.header.h = SCREEN_H;
        s_image_dsc.header.stride = SCREEN_W * 4u;
        s_image_dsc.data_size = PREVIEW_BYTES;
        crop_source_for_apply();
        s_image_dsc.data = s_pixels;
        lv_image_set_src(s_image, &s_image_dsc);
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
        if (result == IMAGE_LOAD_TOO_LARGE) {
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
    s_render_buffers_ready = true;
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

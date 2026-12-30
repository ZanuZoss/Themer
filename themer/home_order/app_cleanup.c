/* app_cleanup.c: delete the leftovers of removed apps.
 *
 * What belongs to an app hb.<name>:
 *   /Data/Themer/Settings/Icons/A-hb.<name>.bmh   its themed icon (50 KB)
 *   /Data/<Name>                                  its data folder, when the name is the same apart from case, spaces
 *                                                 and punctuation (hb.road_rush: /Data/RoadRush)
 * Folders with a name that matches no removed app are left alone, and so are the ones below: shared by several apps,
 * or holding things people wrote themselves, which no reinstall brings back.
 *
 * An app counts as removed only when NanoApps did not register it and nothing in /Apps carries its ID or name, at
 * two startups in a row. So a failed copy, an app the installed NanoApps cannot run, or an app deleted in order to
 * install a new version loses nothing. */
#include "app_cleanup.h"
#include "hb_sdk.h"
#include "hb_heap.h"

#define LIST_PATH   "/Data/Themer/Settings/apps.txt"    /* one ID per line; "-" in front: gone at the last startup */
#define ICON_DIR    "/Data/Themer/Settings/Icons"
#define NAME_SIZE   64u
#define NAMES_MAX   192
#define ID_SIZE     24u
#define IDS_MAX     160
#define MANIFEST_MAX (64u * 1024u)

typedef struct { char id[ID_SIZE]; uint8_t gone; } entry_t;

typedef struct {
    home_app_fn app;
    void *context;
    char (*folders)[NAME_SIZE];         /* in /Apps */
    int folder_count;
    entry_t entry[IDS_MAX];
    int count;
    char text[IDS_MAX * (ID_SIZE + 1u) + 1u], old[IDS_MAX * (ID_SIZE + 1u) + 1u];
} work_t;

static const char *const s_keep[] = {
    /* shared */
    "themer", "settings", "tethering", "homesnapshots", "data",
    /* written or collected by the user */
    "notes", "paint", "passwords", "contacts", "calendar", "reminders", "wallet", "books", "countdowndays",
};
/* Files directly in /Data. */
static const struct { const char *id, *path; } s_files[] = {
    { "hb.cookie_clicker", "/Data/CookieNano3A.sav" }, { "hb.cookie_clicker", "/Data/CookieNano3B.sav" },
};

static int equal(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static char *add(char *out, const char *text) { while (*text) *out++ = *text++; *out = 0; return out; }

/* The next letter or digit, in lower case. */
static char next(const char **p, const char *end)
{
    while (*p < end) {
        char c = *(*p)++;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (uint8_t)c >= 0x80u) return c;
    }
    return 0;
}

static const char *end_of(const char *p) { while (*p) p++; return p; }

static int same_name(const char *a, const char *a_end, const char *b)
{
    const char *b_end = end_of(b);
    char x, y;
    int length = -1;
    do { x = next(&a, a_end); y = next(&b, b_end); length++; } while (x && x == y);
    return x == y && length > 0;
}

static int valid_id(const char *id)
{
    uint32_t i;
    if (id[0] != 'h' || id[1] != 'b' || id[2] != '.' || !id[3]) return 0;
    for (i = 3; id[i]; i++) {
        char c = id[i];
        if (i >= ID_SIZE - 1u || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                                   c == '_' || c == '-')) return 0;
    }
    return 1;
}

/* Names in a folder, collected before anything else touches the disk. -1 if they cannot all be listed. */
static int list(const char *path, int want_dirs, char (*names)[NAME_SIZE])
{
    static char name[256];
    hb_dir_t dir;
    bool is_dir;
    int count = 0;
    if (!hb_fs_is_dir(path)) return -1;
    if (!hb_fs_dir_open(&dir, path, false)) return -1;
    while (count >= 0 && hb_fs_dir_next(&dir, name, sizeof name, &is_dir)) {
        if (name[0] == '.' || (int)is_dir != want_dirs) continue;
        if (count == NAMES_MAX || end_of(name) - name >= (int)NAME_SIZE) { count = -1; break; }
        add(names[count++], name);
    }
    hb_fs_dir_close(&dir);
    return count;
}

static int registered(const work_t *w, const char *id)
{
    const char *other;
    uint32_t i;
    for (i = 0; (other = w->app(w->context, i)) != 0; i++) if (equal(id, other)) return 1;
    return 0;
}

/* Whether some folder in /Apps is this app, runnable or not. When in doubt, yes. */
static int on_disk(const work_t *w, const char *id)
{
    uint32_t length = (uint32_t)(end_of(id) - id), i, j, n;
    int f, found = 0;
    for (f = 0; f < w->folder_count && !found; f++) {
        char path[NAME_SIZE + 32u];
        const char *folder = w->folders[f], *end = end_of(folder), *dot = end;
        uint8_t *data;
        while (dot > folder && *dot != '.') dot--;
        if (same_name(folder, dot > folder ? dot : end, id + 3)) return 1;
        add(add(add(path, "/Apps/"), folder), "/manifest.napp");
        n = hb_fs_size(path);
        if (!n) continue;
        if (n > MANIFEST_MAX || !(data = hb_os_alloc(n))) return 1;
        if (hb_fs_read(path, data, n) != n) found = 1;
        for (i = 0; !found && i + length < n; i++) {
            for (j = 0; j < length && data[i + j] == (uint8_t)id[j]; j++) {}
            found = j == length && !data[i + j];
        }
        hb_os_free(data);
    }
    return found;
}

/* Delete what the app left. 0 if something is still there. */
static int clean(const work_t *w, const char *id, char (*names)[NAME_SIZE])
{
    char path[NAME_SIZE + 48u];
    const char *other;
    int i, count, ok = 1;
    uint32_t k;

    add(add(add(path, ICON_DIR "/A-"), id), ".bmh");
    if (hb_fs_exists(path) && !hb_fs_remove(path)) ok = 0;
    for (k = 0; k < sizeof s_files / sizeof s_files[0]; k++)
        if (equal(id, s_files[k].id) && hb_fs_exists(s_files[k].path) && !hb_fs_remove(s_files[k].path)) ok = 0;
    for (k = 0; k < sizeof s_keep / sizeof s_keep[0]; k++) if (same_name(id + 3, end_of(id), s_keep[k])) return ok;
    /* hb.road-rush may have replaced hb.road_rush */
    for (k = 0; (other = w->app(w->context, k)) != 0; k++)
        if (valid_id(other) && same_name(id + 3, end_of(id), other + 3)) return ok;
    count = list("/Data", 1, names);
    for (i = 0; i < count; i++)
        if (same_name(names[i], end_of(names[i]), id + 3)) {
            add(add(path, "/Data/"), names[i]);
            if (!hb_fs_rmrf(path)) ok = 0;
        }
    return ok && count >= 0;
}

static entry_t *note(work_t *w, const char *id, int gone)
{
    entry_t *e;
    int i;
    if (!valid_id(id)) return 0;
    for (i = 0; i < w->count; i++) if (equal(w->entry[i].id, id)) return &w->entry[i];
    if (w->count == IDS_MAX) return 0;
    e = &w->entry[w->count++];
    add(e->id, id);
    e->gone = (uint8_t)gone;
    return e;
}

static int run(work_t *w, char (*names)[NAME_SIZE])
{
    uint32_t i, n;
    int k, count, cleaned = 0;
    const char *id;
    char *p, *out;

    w->folder_count = list("/Apps", 1, w->folders);
    if (w->folder_count < 0) return 0;          /* cannot tell what is installed */
    for (i = 0; (id = w->app(w->context, i)) != 0; i++) (void)note(w, id, 0);
    if (!w->count) return 0;

    n = hb_fs_read(LIST_PATH, w->old, sizeof w->old - 1u);
    w->old[n < sizeof w->old ? n : 0u] = 0;
    (void)add(w->text, w->old);
    for (p = w->text; *p; ) {
        char *line = p;
        int gone;
        entry_t *e;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        gone = *line == '-';
        line += gone;
        if (!valid_id(line) || registered(w, line)) continue;
        if (on_disk(w, line)) { (void)note(w, line, 0); continue; }
        if (gone && clean(w, line, names)) { cleaned++; continue; }
        e = note(w, line, 1);
        if (e) e->gone = 1;
    }
    /* Icons of apps removed before this list existed. */
    count = list(ICON_DIR, 0, names);
    for (k = 0; k < count; k++) {
        char *name = names[k], *dot = name;
        if (name[0] != 'A' || name[1] != '-') continue;
        while (*dot) dot++;
        if (dot - name < 7 || !equal(dot - 4, ".bmh")) continue;
        dot[-4] = 0;
        if (valid_id(name + 2) && !registered(w, name + 2) && !on_disk(w, name + 2)) (void)note(w, name + 2, 1);
    }
    out = w->text;
    *out = 0;
    for (k = 0; k < w->count; k++) {
        if (w->entry[k].gone) out = add(out, "-");
        out = add(add(out, w->entry[k].id), "\n");
    }
    if (!equal(w->text, w->old)) (void)hb_fs_write(LIST_PATH, w->text, (uint32_t)(out - w->text));
    return cleaned;
}

int app_cleanup_run(home_app_fn app, void *context)
{
    uint32_t names_size = NAMES_MAX * NAME_SIZE, i;
    uint8_t *memory = hb_os_alloc(sizeof(work_t) + 2u * names_size);
    work_t *w = (work_t *)memory;
    int cleaned;
    if (!memory) return 0;
    for (i = 0; i < sizeof *w; i++) memory[i] = 0;
    w->app = app;
    w->context = context;
    w->folders = (char (*)[NAME_SIZE])(memory + sizeof *w);
    cleaned = run(w, (char (*)[NAME_SIZE])(memory + sizeof *w + names_size));
    hb_os_free(memory);
    return cleaned;
}

/* home_order.c: keeps the Home Screen arrangement across restarts.
 *
 * The iPod stores the arrangement itself, in /iPod_Control/Device/IconState.plist. At startup it reads that file
 * before NanoApps has added its apps, forgets the apps it does not know yet, and then saves the file again for every
 * app NanoApps adds, at the end of the list. That is how the arrangement gets lost.
 *
 * This add-on is appended to /Library/resident.hbapp by Themer (themer_v4_patcher.c), and runs in place of the
 * resident's call that adds the apps. It holds the saves back while the apps are added, puts the arrangement back,
 * and from then on copies the file whenever the iPod saves it. There is nothing to set up.
 *
 * With NanoApps' Layouts and a startup default chosen there, that default is restored as before; moving an app
 * afterwards clears it (the saved layout itself stays), so that the last thing the user did is what counts. */
#include "home_layout.h"
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_app_bundle.h"
#include "hb_silver_res.h"
#include <string.h>

#define STATE_PATH      "/iPod_Control/Device/IconState.plist"
#define SAVED_PATH      "/Data/Themer/Settings/home_order.plist"
#define SAVED_COPY      "/Data/Themer/Settings/home_order.bak"  /* in case the power goes while SAVED_PATH is written */
#define LAYOUTS_DEFAULT "/Data/HomeSnapshots/default.txt"
#define LAYOUTS_REQUEST "/Data/HomeSnapshots/restore-request.txt"
#define HIDDEN_PATH     "/Data/Themer/Settings/hidden_apps.txt"
#define HIDDEN_MAX      (4u * 1024u)
#define FILE_MAX        (64u * 1024u)

/* The Home Screen's model class (firmware 1.1.2). */
#define T(address)      ((address) | 1u)
#define MODEL_VTABLE    0x087e8904u
#define SLOT_LOOKUP     0x090u
#define SLOT_REBUILD    0x0b8u
#define SLOT_SAVE       0x170u
#define SLOT_LOAD       0x174u
#define STOCK_LOOKUP    T(0x084b3026u)
#define STOCK_REBUILD   T(0x0849a258u)
#define STOCK_SAVE      T(0x08499380u)
#define STOCK_LOAD      T(0x084997f4u)
#define MODEL_PAGES     0x88u                   /* vector of pages, each a vector of 12 bytes */
#define GET_MODEL       ((void *(*)(void))T(0x084084b4u))
#define PER_PAGE        ((int (*)(void *))T(0x084b2fe8u))
#define PAGE_DESTROY    ((void (*)(void *))T(0x08426ae8u))
#define STRING_INIT     ((void *(*)(void *, const char *, void *))T(0x0842d8bcu))
#define STRING_DESTROY  ((void (*)(void *))T(0x0842d8f4u))
typedef int (*model_fn)(void *model);
#define LOAD_STATE      ((model_fn)STOCK_LOAD)
#define SAVE_STATE      ((model_fn)STOCK_SAVE)

typedef int (*register_fn)(const void *pack, void *(*alloc)(uint32_t), void (*trace)(const char *, uint32_t, uint32_t),
                           void *apps, int max, void *screen, void *node, int to_os, const void *files);
int home_order_register(const void *pack, void *(*alloc)(uint32_t), void (*trace)(const char *, uint32_t, uint32_t),
                        void *apps, int max, void *screen, void *node, int to_os, const void *files);

/* How the installer finds this add-on in a resident, and connects it: `next` is the call it takes the place of. */
#define STR2(x) #x
#define STR(x)  STR2(x)
#define HOME_ORDER_VERSION 2
__asm__(
    ".pushsection .data.record,\"aw\"\n"
    ".balign 4\n"
    ".global home_order_record\n"
    "home_order_record:\n"
    ".ascii \"THEMER_HOME_ORDER_RECORD\"\n"
    ".word " STR(HOME_ORDER_VERSION) "\n"
    ".word home_order_register\n"
    ".word home_order_register\n"           /* next */
    ".popsection\n");
extern const volatile struct { char mark[24]; uint32_t version, start; register_fn next; } home_order_record;

typedef struct { uint8_t *data; uint32_t size; } file_t;

enum { OFF, HOLD, WATCH, FOLLOW };
/* HOLD: the apps are being added, nothing is saved.
 * WATCH: the order on screen may not be the user's; copy it once they move something.
 * FOLLOW: copy every save. */
static uint8_t s_mode, s_busy;
static model_fn s_next_save;
static const uint8_t *s_pack;
static uint32_t s_saved_sum;
static char s_hidden[HIDDEN_MAX];
static uint32_t s_hidden_len;

/* hidden_apps.txt has one "sbid|display name" per line. */
static int hidden_id(const char *id, uint32_t length)
{
    uint32_t at = 0;
    while (at < s_hidden_len) {
        uint32_t end = at, next;
        while (end < s_hidden_len && s_hidden[end] != '|' && s_hidden[end] != '\n' && s_hidden[end] != '\r') ++end;
        if (end - at == length && memcmp(s_hidden + at, id, length) == 0) return 1;
        next = end;
        while (next < s_hidden_len && s_hidden[next] != '\n') ++next;
        while (next < s_hidden_len && (s_hidden[next] == '\n' || s_hidden[next] == '\r')) ++next;
        at = next;
    }
    return 0;
}

static uint32_t checksum(const file_t *f)
{
    uint32_t h = 0x811c9dc5u, i;
    for (i = 0; i < f->size; i++) h = (h ^ f->data[i]) * 0x01000193u;
    return h;
}

static void drop(file_t *f) { hb_os_free(f->data); f->data = 0; f->size = 0; }

/* Read a plist whose icon list is readable. */
static int take(file_t *f, const char *path)
{
    f->size = hb_fs_size(path);
    f->data = f->size && f->size <= FILE_MAX ? hb_os_alloc(f->size) : 0;
    if (f->data && hb_fs_read(path, f->data, f->size) == f->size && home_layout_valid(f->data, f->size)) return 1;
    drop(f);
    return 0;
}

static int keep(const file_t *f)
{
    uint32_t sum = checksum(f);
    if (sum == s_saved_sum) return 1;
    if (!hb_fs_is_dir("/Data/Themer/Settings")) {
        (void)hb_fs_mkdir("/Data");
        (void)hb_fs_mkdir("/Data/Themer");
        (void)hb_fs_mkdir("/Data/Themer/Settings");
    }
    if (!hb_fs_write(SAVED_PATH, f->data, f->size)) return 0;
    s_saved_sum = sum;
    (void)hb_fs_write(SAVED_COPY, f->data, f->size);
    return 1;
}

/* A layout chosen in Layouts ("S001"), which the resident restores at startup. */
static int chosen(const char *path)
{
    char text[2] = {0};
    return hb_fs_read(path, text, 1u) == 1u && text[0] == 'S';
}

/* ---- the installed apps, from the pack the resident registers ---- */
static const char *app_id(void *context, uint32_t index)
{
    const hb_app_pack_t *pack = (const hb_app_pack_t *)s_pack;
    const hb_app_bundle_t *app;
    (void)context;
    if (!pack || pack->magic != HB_APP_PACK_MAGIC || pack->count > 64u || index >= pack->count) return 0;
    app = (const hb_app_bundle_t *)(s_pack + ((const uint32_t *)(pack + 1))[index]);
    return app->magic == HB_APP_BUNDLE_MAGIC ? (const char *)app + app->sbid_off : "";
}

static int known(void *model, const char *id, uint32_t length)
{
    char text[HOME_MAX_ID + 1u];
    uint32_t object[8] = {0}, extra = 0, i;
    int found;
    if (!length || length > HOME_MAX_ID || hidden_id(id, length)) return 0;
    for (i = 0; i < length; i++) text[i] = id[i];
    text[length] = 0;
    found = ((int (*)(void *, void *))STOCK_LOOKUP)(model, STRING_INIT(object, text, &extra)) != 0;
    STRING_DESTROY(object);
    return found;
}

/* ---- */
static int save_hook(void *model)
{
    file_t before = {0}, after = {0};
    int result, watching;

    if (s_mode == HOLD) return 1;
    if (s_busy || s_mode == OFF) return s_next_save(model);
    s_busy = 1;                             /* disk access can let other Home Screen work in */
    watching = s_mode == WATCH;
    if (watching) (void)take(&before, STATE_PATH);
    result = s_next_save(model);
    if (result == 1 && (!watching || before.data) && take(&after, STATE_PATH)) {
        if (!watching) {
            (void)keep(&after);
        } else if (home_layout_rearranged(before.data, before.size, after.data, after.size) && keep(&after)) {
            if (chosen(LAYOUTS_DEFAULT)) (void)hb_fs_remove(LAYOUTS_DEFAULT);
            s_mode = FOLLOW;
        }
    }
    drop(&after);
    drop(&before);
    s_busy = 0;
    return result;
}

static int clear_pages(uint8_t *model)
{
    uint32_t *pages = (uint32_t *)(model + MODEL_PAGES), page;
    if (pages[1] < pages[0] || pages[2] < pages[1] || (pages[1] - pages[0]) % 12u) return 0;
    for (page = pages[0]; page < pages[1]; page += 12u) PAGE_DESTROY((void *)(uintptr_t)page);
    pages[1] = pages[0];
    return 1;
}

static int show(uint8_t *model, const file_t *f)
{
    return hb_fs_write(STATE_PATH, f->data, f->size) && clear_pages(model) && LOAD_STATE(model) == 1;
}

/* Put `saved` on the Home Screen, with what is installed now. `now` is the file as it was before the apps were added. */
static int restore(uint8_t *model, const file_t *saved, const file_t *now)
{
    file_t merged = {0}, check = {0};
    int per_page = PER_PAGE(model), ok = 0;
    const file_t *current = now->data ? now : saved;

    if (per_page <= 0) return 0;
    merged.size = home_layout_merge(saved->data, saved->size, current->data, current->size, known, app_id, model,
                                    (uint32_t)per_page, 0, 0);
    if (!merged.size || merged.size > FILE_MAX || !(merged.data = hb_os_alloc(merged.size))) return 0;
    if (home_layout_merge(saved->data, saved->size, current->data, current->size, known, app_id, model,
                          (uint32_t)per_page, merged.data, merged.size) == merged.size) {
        ok = show(model, &merged) && SAVE_STATE(model) == 1 && take(&check, STATE_PATH) &&
             home_layout_same(merged.data, merged.size, check.data, check.size);
        ((void (*)(void *, void *))STOCK_REBUILD)(model, model + MODEL_PAGES);
        hb_silver_home_reload();
    }
    drop(&check);
    drop(&merged);
    return ok;
}

/* Take the save slot, on top of whatever has it. Nothing is changed in an unknown firmware. */
static int install(const uint8_t *model)
{
    volatile uint32_t *vtable = (volatile uint32_t *)(uintptr_t)MODEL_VTABLE;
    uint32_t save;
    if (!model || *(const uint32_t *)model != MODEL_VTABLE || vtable[SLOT_LOOKUP / 4u] != STOCK_LOOKUP ||
        vtable[SLOT_REBUILD / 4u] != STOCK_REBUILD) return 0;
    save = vtable[SLOT_SAVE / 4u];
    if (!(save & 1u) || save < 0x08000000u || save >= 0x0c000000u) return 0;
    if (save == STOCK_SAVE && vtable[SLOT_LOAD / 4u] != STOCK_LOAD) return 0;
    s_next_save = (model_fn)(uintptr_t)save;
    s_mode = HOLD;
    __sync_synchronize();
    if (!__sync_bool_compare_and_swap(&vtable[SLOT_SAVE / 4u], save, (uint32_t)(uintptr_t)&save_hook | 1u)) return 0;
    hb_icache_invalidate(MODEL_VTABLE + SLOT_SAVE, 4u);
    return 1;
}

__attribute__((used, noinline))
int home_order_register(const void *pack, void *(*alloc)(uint32_t), void (*trace)(const char *, uint32_t, uint32_t),
                        void *apps, int max, void *screen, void *node, int to_os, const void *files)
{
    static uint8_t s_ran;
    file_t saved = {0}, now = {0};
    uint8_t *model;
    int count, layouts, restored = 0;

    if (s_ran || !to_os || !pack || !install(model = GET_MODEL()))
        return home_order_record.next(pack, alloc, trace, apps, max, screen, node, to_os, files);
    s_ran = 1;
    s_pack = pack;
    s_hidden_len = hb_fs_size(HIDDEN_PATH);
    if (s_hidden_len >= sizeof(s_hidden) ||
        hb_fs_read(HIDDEN_PATH, s_hidden, s_hidden_len) != s_hidden_len) s_hidden_len = 0;
    layouts = s_next_save != SAVE_STATE;    /* the resident has Layouts' restore service */
    (void)take(&now, STATE_PATH);
    if (!take(&saved, SAVED_PATH)) (void)take(&saved, SAVED_COPY);
    if (saved.data) s_saved_sum = checksum(&saved);

    count = home_order_record.next(pack, alloc, trace, apps, max, screen, node, to_os, files);

    if (layouts && (chosen(LAYOUTS_DEFAULT) || chosen(LAYOUTS_REQUEST))) {
        s_mode = WATCH;                     /* restored by the resident, right after this returns */
    } else {
        /* The first time, start from what the iPod had; also after a layout was loaded in Layouts, which writes the
         * file without a save. */
        const file_t *use = now.data && (!saved.data || (layouts &&
            home_layout_covers(now.data, now.size, saved.data, saved.size, known, model))) ? &now : &saved;
        restored = use->data && restore(model, use, &now);
        if (restored) {
            file_t shown = {0};
            if (take(&shown, STATE_PATH)) (void)keep(&shown);
            drop(&shown);
        } else if (!now.data || !restore(model, &now, &now)) {
            (void)s_next_save(model);           /* the saves held back are due */
        }
        /* After a failure, what is on screen is not the user's order. */
        s_mode = restored || !saved.data ? FOLLOW : WATCH;
    }
    drop(&now);
    drop(&saved);
    if (trace) trace("HOMEORD ", (uint32_t)s_mode << 8 | (uint32_t)restored, 0u);
    return count;
}

/* The compiler calls this to clear variables. */
__attribute__((used, optimize("no-tree-loop-distribute-patterns")))
void *memset(void *to, int value, __SIZE_TYPE__ n)
{
    uint8_t *p = (uint8_t *)to;
    while (n--) *p++ = (uint8_t)value;
    return to;
}

/* The build needs an entry point; the resident keeps its own. */
__attribute__((used)) void payload_entry(void) { (void)home_order_record.version; }

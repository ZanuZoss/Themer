/* home_layout.c: see home_layout.h. */
#include "home_layout.h"

typedef struct {
    uint32_t start[HOME_MAX_ITEMS];
    uint8_t  length[HOME_MAX_ITEMS];
    uint8_t  page[HOME_MAX_ITEMS];
    uint32_t count, pages;
    uint32_t list_start, list_end;      /* the inside of the outer <array> */
} layout_t;

/* Off the firmware task's stack. */
static layout_t s_a, s_b;

#define LEN(text) ((uint32_t)sizeof(text) - 1u)
static const char ARRAY[] = "<array>", ARRAY_END[] = "</array>", STRING[] = "<string>", STRING_END[] = "</string>";

static int at_text(const uint8_t *d, uint32_t n, uint32_t at, const char *text, uint32_t len)
{
    uint32_t i;
    if (at > n || len > n - at) return 0;
    for (i = 0; i < len; i++)
        if (d[at + i] != (uint8_t)text[i]) return 0;
    return 1;
}

static int find_text(const uint8_t *d, uint32_t n, uint32_t from, const char *text, uint32_t len, uint32_t *found)
{
    for (; from <= n && len <= n - from; from++)
        if (at_text(d, n, from, text, len)) { *found = from; return 1; }
    return 0;
}

static void skip_space(const uint8_t *d, uint32_t n, uint32_t *at)
{
    while (*at < n && (d[*at] == ' ' || d[*at] == '\t' || d[*at] == '\r' || d[*at] == '\n')) (*at)++;
}

static int id_char(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

static int find_id(const uint8_t *xml, const layout_t *l, const uint8_t *id, uint32_t length)
{
    uint32_t i;
    for (i = 0; i < l->count; i++)
        if (l->length[i] == length && at_text(id, length, 0, (const char *)xml + l->start[i], length)) return (int)i;
    return -1;
}

static int parse(const uint8_t *xml, uint32_t n, layout_t *l)
{
    static const char key[] = "<key>sbIconList</key>", plist_end[] = "</plist>";
    uint32_t at, end;

    l->count = l->pages = 0;
    if (!xml || !find_text(xml, n, 0, key, LEN(key), &at)) return 0;
    at += LEN(key);
    skip_space(xml, n, &at);
    if (!at_text(xml, n, at, ARRAY, LEN(ARRAY))) return 0;
    at += LEN(ARRAY);
    l->list_start = at;
    for (;;) {
        uint32_t first = l->count;
        skip_space(xml, n, &at);
        if (at_text(xml, n, at, ARRAY_END, LEN(ARRAY_END))) {
            l->list_end = at;
            /* A file cut short by a power loss has no end. */
            return l->count && find_text(xml, n, at, plist_end, LEN(plist_end), &end);
        }
        if (l->pages >= HOME_MAX_PAGES || !at_text(xml, n, at, ARRAY, LEN(ARRAY))) return 0;
        at += LEN(ARRAY);
        for (;;) {
            uint32_t start, i;
            skip_space(xml, n, &at);
            if (at_text(xml, n, at, ARRAY_END, LEN(ARRAY_END))) {
                if (l->count == first) return 0;
                l->pages++;
                at += LEN(ARRAY_END);
                break;
            }
            if (l->count >= HOME_MAX_ITEMS || !at_text(xml, n, at, STRING, LEN(STRING))) return 0;
            start = at + LEN(STRING);
            if (!find_text(xml, n, start, STRING_END, LEN(STRING_END), &end) || end == start || end - start > HOME_MAX_ID)
                return 0;
            for (i = start; i < end; i++) if (!id_char(xml[i])) return 0;
            if (find_id(xml, l, xml + start, end - start) >= 0) return 0;
            l->start[l->count] = start;
            l->length[l->count] = (uint8_t)(end - start);
            l->page[l->count++] = (uint8_t)l->pages;
            at = end + LEN(STRING_END);
        }
    }
}

int home_layout_valid(const uint8_t *xml, uint32_t size) { return parse(xml, size, &s_a); }

int home_layout_same(const uint8_t *a, uint32_t a_size, const uint8_t *b, uint32_t b_size)
{
    uint32_t i;
    if (!parse(a, a_size, &s_a) || !parse(b, b_size, &s_b) || s_a.count != s_b.count) return 0;
    for (i = 0; i < s_a.count; i++)
        if (s_a.page[i] != s_b.page[i] || find_id(b, &s_b, a + s_a.start[i], s_a.length[i]) != (int)i) return 0;
    return 1;
}

int home_layout_rearranged(const uint8_t *before, uint32_t before_size, const uint8_t *after, uint32_t after_size)
{
    uint32_t i;
    int last = -1, same_set, at;
    if (!parse(before, before_size, &s_a) || !parse(after, after_size, &s_b)) return 0;
    same_set = s_a.count == s_b.count;
    for (i = 0; i < s_a.count; i++) {
        at = find_id(after, &s_b, before + s_a.start[i], s_a.length[i]);
        if (at < 0) { same_set = 0; continue; }
        if (at < last) return 1;
        last = at;
    }
    if (same_set)
        for (i = 0; i < s_a.count; i++) if (s_a.page[i] != s_b.page[i]) return 1;
    return 0;
}

int home_layout_covers(const uint8_t *xml, uint32_t size, const uint8_t *other, uint32_t other_size,
                       home_known_fn known, void *context)
{
    uint32_t i;
    if (!parse(xml, size, &s_a) || !parse(other, other_size, &s_b)) return 0;
    for (i = 0; i < s_b.count; i++)
        if (find_id(xml, &s_a, other + s_b.start[i], s_b.length[i]) < 0 &&
            known(context, (const char *)other + s_b.start[i], s_b.length[i])) return 0;
    return 1;
}

typedef struct { uint8_t *out; uint32_t capacity, used, per_page, on_page, pages; int full; } writer_t;

static void put(writer_t *w, const void *data, uint32_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t i;
    if (w->full || (w->out && n > w->capacity - w->used)) { w->full = 1; return; }
    if (w->out) for (i = 0; i < n; i++) w->out[w->used + i] = p[i];
    w->used += n;
}

static void put_icon(writer_t *w, const uint8_t *id, uint32_t n)
{
    if (!w->on_page) {
        if (++w->pages > HOME_MAX_PAGES) w->full = 1;
        put(w, ARRAY, LEN(ARRAY));
    }
    put(w, STRING, LEN(STRING)); put(w, id, n); put(w, STRING_END, LEN(STRING_END));
    if (++w->on_page >= w->per_page) { put(w, ARRAY_END, LEN(ARRAY_END)); w->on_page = 0; }
}

uint32_t home_layout_merge(const uint8_t *saved, uint32_t saved_size, const uint8_t *current, uint32_t current_size,
                           home_known_fn known, home_app_fn app, void *context, uint32_t per_page,
                           uint8_t *output, uint32_t capacity)
{
    writer_t w = { output, capacity, 0, per_page, 0, 0, 0 };
    uint32_t i, n, total = 0, last;
    const char *id;

    if (!per_page || !parse(saved, saved_size, &s_a) || !parse(current, current_size, &s_b)) return 0;
    for (i = 0; i < s_a.count; i++)
        total += known(context, (const char *)saved + s_a.start[i], s_a.length[i]) != 0;
    if (total == s_a.count) {
        last = s_a.count - 1u;
        for (n = 0; n < s_a.count; n++) w.on_page += s_a.page[n] == s_a.page[last];
        w.pages = s_a.pages;
        if (w.on_page < per_page) {     /* leave the last page open for new apps */
            put(&w, saved, s_a.start[last] + s_a.length[last]);
            put(&w, STRING_END, LEN(STRING_END));
        } else {
            put(&w, saved, s_a.list_end);
            w.on_page = 0;
        }
    } else {
        put(&w, saved, s_a.list_start);
        for (i = 0; i < s_a.count; i++)
            if (known(context, (const char *)saved + s_a.start[i], s_a.length[i]))
                put_icon(&w, saved + s_a.start[i], s_a.length[i]);
    }
    for (i = 0; i < s_b.count; i++)
        if (find_id(saved, &s_a, current + s_b.start[i], s_b.length[i]) < 0 &&
            known(context, (const char *)current + s_b.start[i], s_b.length[i])) {
            put_icon(&w, current + s_b.start[i], s_b.length[i]);
            total++;
        }
    for (i = 0; (id = app(context, i)) != 0; i++) {
        uint32_t j;
        int twice = 0;
        for (n = 0; id[n]; n++) if (!id_char((uint8_t)id[n])) return 0;
        if (!n || n > HOME_MAX_ID) return 0;
        for (j = 0; j < i && !twice; j++) {
            const char *other = app(context, j);
            uint32_t k = 0;
            while (other[k] && other[k] == id[k]) k++;
            twice = other[k] == id[k];
        }
        if (twice || find_id(saved, &s_a, (const uint8_t *)id, n) >= 0 || find_id(current, &s_b, (const uint8_t *)id, n) >= 0 ||
            !known(context, id, n)) continue;   /* an app the Home Screen refused is not on it: nothing to place */
        put_icon(&w, (const uint8_t *)id, n);
        total++;
    }
    if (!total || total > HOME_MAX_ITEMS) return 0;
    if (w.on_page) put(&w, ARRAY_END, LEN(ARRAY_END));
    put(&w, saved + s_a.list_end, saved_size - s_a.list_end);
    return w.full ? 0 : w.used;
}

/* See themer_jpg.h. Follows ITU T.81. Keeps only the n x n lowest frequencies of
 * each 8x8 block, which is all a picture at n/8 size needs. */
#include "hb_sdk.h"
#include "hb_heap.h"
#include "themer_jpg.h"

typedef struct {
    uint16_t fast[512];             /* 9-bit lookup: (length << 8) | symbol */
    int32_t  maxcode[17], delta[17];
    uint8_t  sym[256];
    uint8_t  ok;
} huff_t;

typedef struct {
    int id, h, v, q, td, ta, dc;
    uint32_t bw, bh;                /* blocks used by the picture */
    uint32_t sw, sh;                /* blocks stored (whole MCUs) */
    int16_t  *coef;                 /* sw*sh*n*n */
    uint32_t *nz;                   /* 2 words a block: which of 64 are not zero */
    uint8_t  *band;                 /* one MCU row of pixels */
} comp_t;

typedef struct {
    const uint8_t *f;
    uint32_t len, pos;
    uint32_t bits;
    int nbits, marker;
    uint16_t qt[4][64];
    huff_t dc[4], ac[4];
    comp_t c[3];
    int ncomp, hmax, vmax, n, progressive;
    uint32_t w, h, mw, mh, restart, eobrun;
} jpg_t;

static const uint8_t ZZ[64] = {
     0, 1, 8,16, 9, 2, 3,10,17,24,32,25,18,11, 4, 5,12,19,26,33,40,48,41,34,27,20,13, 6, 7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63 };

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static void zero(void *p, uint32_t n) { volatile uint8_t *b = p; while (n--) *b++ = 0; }

/* ---- header -------------------------------------------------------------- */

static int exif_orient(const uint8_t *p, uint32_t n)
{
    if (n < 16 || p[0] != 'E' || p[1] != 'x' || p[2] != 'i' || p[3] != 'f') return 1;
    p += 6; n -= 6;
    int le = p[0] == 'I';
#define U16(o) (le ? (uint32_t)p[(o) + 1] << 8 | p[o] : be16(p + (o)))
#define U32(o) (le ? U16((o) + 2) << 16 | U16(o) : U16(o) << 16 | U16((o) + 2))
    uint32_t at = U32(4);
    if (at > n || n - at < 2) return 1;
    uint32_t cnt = U16(at);
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t e = at + 2 + i * 12;
        if (e + 12 > n) break;
        if (U16(e) == 0x0112) { uint32_t o = U16(e + 8); return o >= 1 && o <= 8 ? (int)o : 1; }
    }
    return 1;
#undef U16
#undef U32
}

/* Next marker segment; returns the marker or -1. */
static int next_marker(const uint8_t *f, uint32_t len, uint32_t *pos)
{
    uint32_t p = *pos;
    while (p + 1 < len) {
        if (f[p] != 0xff) { p++; continue; }
        int m = f[p + 1];
        if (m == 0xff) { p++; continue; }
        if (m == 0 || (m >= 0xd0 && m <= 0xd7)) { p += 2; continue; }
        *pos = p + 2;
        return m;
    }
    return -1;
}

int themer_jpg_info(const uint8_t *f, uint32_t len, themer_jpg_info_t *out)
{
    if (len < 4 || f[0] != 0xff || f[1] != 0xd8) return THEMER_JPG_BAD;
    uint32_t pos = 2;
    int found = 0;
    out->orient = 1;
    for (;;) {
        int m = next_marker(f, len, &pos);
        if (m < 0 || m == 0xd9 || pos + 2 > len) return THEMER_JPG_BAD;
        uint32_t n = be16(f + pos);
        if (n < 2 || n > len - pos) return THEMER_JPG_BAD;
        if (m == 0xe1) { int o = exif_orient(f + pos + 2, n - 2); if (o != 1) out->orient = o; }
        if (m >= 0xc0 && m <= 0xc2) {
            if (n < 8 || f[pos + 2] != 8) return THEMER_JPG_UNSUPPORTED;
            out->h = be16(f + pos + 3);
            out->w = be16(f + pos + 5);
            if (!out->w || !out->h) return THEMER_JPG_BAD;
            if (out->w > 8192 || out->h > 8192) return THEMER_JPG_NO_MEMORY;
            if (found) return THEMER_JPG_BAD;
            found = 1;
        }
        if (m >= 0xc3 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) return THEMER_JPG_UNSUPPORTED;
        /* EXIF can legally follow the frame header. Keep looking until the
         * compressed data starts; only then are the headers complete. */
        if (m == 0xda) return found ? THEMER_JPG_OK : THEMER_JPG_BAD;
        pos += n;
    }
}

/* ---- bits ---------------------------------------------------------------- */

static void fill(jpg_t *j)
{
    while (j->nbits <= 24) {
        uint32_t b = 0;
        if (!j->marker && j->pos < j->len) {
            b = j->f[j->pos];
            if (b == 0xff) {
                if (j->pos + 1 < j->len && j->f[j->pos + 1] == 0) j->pos += 2;
                else { j->marker = 1; b = 0; }
            } else j->pos++;
        }
        j->bits |= b << (24 - j->nbits);
        j->nbits += 8;
    }
}

static uint32_t get(jpg_t *j, int n)        /* n <= 16 */
{
    if (!n) return 0;
    if (j->nbits < n) fill(j);
    uint32_t v = j->bits >> (32 - n);
    j->bits <<= n;
    j->nbits -= n;
    return v;
}

static int extend(uint32_t v, int s)
{
    return s && v < (1u << (s - 1)) ? (int)v - (1 << s) + 1 : (int)v;
}

static int build_huff(huff_t *h, const uint8_t *counts, const uint8_t *syms, int total)
{
    zero(h, sizeof *h);
    for (int i = 0; i < total; i++) h->sym[i] = syms[i];
    int code = 0, k = 0;
    for (int l = 1; l <= 16; l++) {
        h->delta[l] = k - code;
        if (code + counts[l - 1] > (1 << l)) return 0;
        for (int i = 0; i < counts[l - 1]; i++, k++, code++)
            if (l <= 9)
                for (int x = code << (9 - l); x < (code + 1) << (9 - l); x++)
                    h->fast[x] = (uint16_t)(l << 8 | h->sym[k]);
        h->maxcode[l] = counts[l - 1] ? code - 1 : -1;
        code <<= 1;
    }
    h->ok = 1;
    return 1;
}

static int sym(jpg_t *j, const huff_t *h)
{
    if (j->nbits < 16) fill(j);
    uint32_t e = h->fast[j->bits >> 23];
    if (e) { j->bits <<= e >> 8; j->nbits -= e >> 8; return e & 255; }
    for (int l = 10; l <= 16; l++) {
        int c = (int)(j->bits >> (32 - l));
        if (c <= h->maxcode[l]) {
            int i = c + h->delta[l];
            if (i < 0 || i > 255) return -1;
            j->bits <<= l; j->nbits -= l;
            return h->sym[i];
        }
    }
    return -1;
}

/* ---- coefficients -------------------------------------------------------- */

static void put(const jpg_t *j, int16_t *b, int k, int v)
{
    int u = ZZ[k] & 7, w = ZZ[k] >> 3;
    if (u < j->n && w < j->n) b[w * j->n + u] = (int16_t)v;
}

static int16_t *kept(const jpg_t *j, int16_t *b, int k)
{
    int u = ZZ[k] & 7, w = ZZ[k] >> 3;
    return u < j->n && w < j->n ? &b[w * j->n + u] : 0;
}

/* One block of one scan. */
static int block(jpg_t *j, comp_t *c, uint32_t bx, uint32_t by, int ss, int se, int ah, int al)
{
    uint32_t at = by * c->sw + bx;
    int16_t *b = c->coef + at * (uint32_t)(j->n * j->n);
    uint32_t *nz = c->nz ? c->nz + at * 2 : 0;
#define IS_NZ(k)  (nz[(k) >> 5] & (1u << ((k) & 31)))
#define SET_NZ(k) (nz[(k) >> 5] |= 1u << ((k) & 31))
    if (ss == 0) {                                  /* DC (all of it, if baseline) */
        if (ah) { if (get(j, 1)) b[0] = (int16_t)(b[0] | (1 << al)); }
        else {
            int t = sym(j, &j->dc[c->td]);
            if (t < 0 || t > 15) return 0;
            c->dc += extend(get(j, t), t);
            b[0] = (int16_t)(c->dc * (1 << al));
        }
        if (j->progressive) return 1;
        for (int k = 1; k < 64; k++) {
            int rs = sym(j, &j->ac[c->ta]);
            if (rs < 0) return 0;
            int r = rs >> 4, s = rs & 15;
            if (!s) { if (r != 15) break; k += 15; continue; }
            k += r;
            if (k > 63) return 0;
            put(j, b, k, extend(get(j, s), s));
        }
        return 1;
    }
    if (!ah) {                                      /* first AC pass */
        if (j->eobrun) { j->eobrun--; return 1; }
        for (int k = ss; k <= se; k++) {
            int rs = sym(j, &j->ac[c->ta]);
            if (rs < 0) return 0;
            int r = rs >> 4, s = rs & 15;
            if (!s) {
                if (r < 15) { j->eobrun = (1u << r) - 1 + get(j, r); break; }
                k += 15;
                continue;
            }
            k += r;
            if (k > se) return 0;
            put(j, b, k, extend(get(j, s), s) * (1 << al));
            SET_NZ(k);
        }
        return 1;
    }
    int k = ss, p = 1 << al;                        /* AC refinement */
#define REFINE(k) do { if (get(j, 1)) { int16_t *x = kept(j, b, k); \
                       if (x && !(*x & p)) *x = (int16_t)(*x + (*x >= 0 ? p : -p)); } } while (0)
    if (!j->eobrun) {
        for (; k <= se; k++) {
            int rs = sym(j, &j->ac[c->ta]);
            if (rs < 0) return 0;
            int r = rs >> 4, s = rs & 15, v = 0;
            if (s) { if (s != 1) return 0; v = get(j, 1) ? p : -p; }
            else if (r < 15) { j->eobrun = (1u << r) + get(j, r); break; }
            for (; k <= se; k++) {
                if (IS_NZ(k)) REFINE(k);
                else if (r-- == 0) break;
            }
            if (s && k <= se) { put(j, b, k, v); SET_NZ(k); }
        }
    }
    if (j->eobrun) {
        for (; k <= se; k++) if (IS_NZ(k)) REFINE(k);
        j->eobrun--;
    }
    return 1;
#undef REFINE
#undef IS_NZ
#undef SET_NZ
}

static void restart(jpg_t *j)
{
    j->bits = 0; j->nbits = 0; j->marker = 0; j->eobrun = 0;
    while (j->pos + 1 < j->len) {
        if (j->f[j->pos] == 0xff && j->f[j->pos + 1] >= 0xd0 && j->f[j->pos + 1] <= 0xd7) { j->pos += 2; break; }
        if (j->f[j->pos] == 0xff && j->f[j->pos + 1] != 0 && j->f[j->pos + 1] != 0xff) break;
        j->pos++;
    }
    for (int i = 0; i < j->ncomp; i++) j->c[i].dc = 0;
}

static int scan(jpg_t *j, const uint8_t *s, uint32_t n)
{
    comp_t *cs[3];
    int ns = n ? s[0] : 0;
    if (ns < 1 || ns > j->ncomp || n < (uint32_t)(4 + 2 * ns)) return THEMER_JPG_BAD;
    for (int i = 0; i < ns; i++) {
        cs[i] = 0;
        for (int k = 0; k < j->ncomp; k++) if (j->c[k].id == s[1 + 2 * i]) cs[i] = &j->c[k];
        if (!cs[i]) return THEMER_JPG_BAD;
        cs[i]->td = s[2 + 2 * i] >> 4;
        cs[i]->ta = s[2 + 2 * i] & 15;
        if (cs[i]->td > 3 || cs[i]->ta > 3) return THEMER_JPG_BAD;
        cs[i]->dc = 0;
    }
    int ss = s[1 + 2 * ns], se = s[2 + 2 * ns], ah = s[3 + 2 * ns] >> 4, al = s[3 + 2 * ns] & 15;
    if (!j->progressive) { ss = 0; se = 63; ah = al = 0; }
    else if (ss > se || se > 63 || al > 13 || (ss == 0 && se != 0) || (ss && ns != 1)) return THEMER_JPG_BAD;
    if (j->progressive && ss && j->n == 1) return THEMER_JPG_OK;    /* only the DC matters */
    for (int i = 0; i < ns; i++) {
        if ((ss == 0 && !ah && !j->dc[cs[i]->td].ok) ||
            ((ss || !j->progressive) && !j->ac[cs[i]->ta].ok)) return THEMER_JPG_BAD;
    }
    j->bits = 0; j->nbits = 0; j->marker = 0; j->eobrun = 0;
    uint32_t mx = ns > 1 ? j->mw : cs[0]->bw, my = ns > 1 ? j->mh : cs[0]->bh, left = j->restart;
    for (uint32_t y = 0; y < my; y++)
        for (uint32_t x = 0; x < mx; x++) {
            if (j->restart) { if (!left) { restart(j); left = j->restart; } left--; }
            for (int i = 0; i < ns; i++) {
                comp_t *c = cs[i];
                if (ns == 1) { if (!block(j, c, x, y, ss, se, ah, al)) return THEMER_JPG_BAD; continue; }
                for (int v = 0; v < c->v; v++)
                    for (int h = 0; h < c->h; h++)
                        if (!block(j, c, x * c->h + h, y * c->v + v, ss, se, ah, al)) return THEMER_JPG_BAD;
            }
        }
    return THEMER_JPG_OK;
}

/* ---- pixels -------------------------------------------------------------- */

static const int16_t COS16[9] = { 4096, 4017, 3784, 3406, 2896, 2276, 1567, 799, 0 };

static int cos16(int k)             /* cos(k * pi / 16) * 4096 */
{
    k &= 31;
    if (k > 16) k = 32 - k;
    return k > 8 ? -COS16[16 - k] : COS16[k];
}

static void idct(const jpg_t *j, const int16_t *b, const uint16_t *q, const int16_t *tab,
                 uint8_t *out, uint32_t stride)
{
    int n = j->n;
    if (n == 1) {
        int v = 128 + ((b[0] * q[0] + 4) >> 3);
        out[0] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        return;
    }
    int32_t t[64];
    for (int v = 0; v < n; v++)
        for (int x = 0; x < n; x++) {
            int32_t s = 0;
            for (int u = 0; u < n; u++) {
                int32_t f = b[v * n + u] * (int32_t)q[v * 8 + u];
                if (f > 32767) f = 32767; else if (f < -32768) f = -32768;
                s += f * tab[x * 8 + u];
            }
            t[v * 8 + x] = s >> 9;
        }
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            int64_t s = 0;
            for (int v = 0; v < n; v++) s += (int64_t)t[v * 8 + x] * tab[y * 8 + v];
            int p = 128 + (int)((s + (1 << 16)) >> 17);     /* /4096/4096*512/4 */
            out[y * stride + x] = (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
        }
}

static uint8_t clamp(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

static void render(jpg_t *j, const int16_t *tab, uint8_t *rgba,
                   void (*row)(void *, const uint8_t *, uint32_t), void *user)
{
    int n = j->n;
    uint32_t outw = (j->w * n + 7) / 8, outh = (j->h * n + 7) / 8, y = 0;
    for (uint32_t my = 0; my < j->mh && y < outh; my++) {
        for (int i = 0; i < j->ncomp; i++) {
            comp_t *c = &j->c[i];
            uint32_t stride = c->sw * n;
            for (int v = 0; v < c->v; v++)
                for (uint32_t bx = 0; bx < c->sw; bx++)
                    idct(j, c->coef + ((my * c->v + v) * c->sw + bx) * (uint32_t)(n * n), j->qt[c->q], tab,
                         c->band + (uint32_t)v * n * stride + bx * n, stride);
        }
        for (uint32_t r = 0; r < (uint32_t)(j->vmax * n) && y < outh; r++, y++) {
            const uint8_t *p[3] = { 0, 0, 0 };
            for (int i = 0; i < j->ncomp; i++)
                p[i] = j->c[i].band + (r * j->c[i].v / j->vmax) * (j->c[i].sw * n);
            for (uint32_t x = 0; x < outw; x++) {
                uint8_t *o = rgba + x * 4;
                int Y = p[0][x * j->c[0].h / j->hmax];
                if (j->ncomp == 1) { o[0] = o[1] = o[2] = (uint8_t)Y; }
                else {
                    int cb = p[1][x * j->c[1].h / j->hmax] - 128, cr = p[2][x * j->c[2].h / j->hmax] - 128;
                    o[0] = clamp(Y + ((91881 * cr) >> 16));
                    o[1] = clamp(Y - ((22554 * cb + 46802 * cr) >> 16));
                    o[2] = clamp(Y + ((116130 * cb) >> 16));
                }
                o[3] = 255;
            }
            row(user, rgba, y);
        }
    }
}

/* ---- the whole file ------------------------------------------------------ */

static int frame(jpg_t *j, const uint8_t *s, uint32_t n)
{
    if (j->ncomp || n < 6) return THEMER_JPG_BAD;
    int nc = s[5];
    if ((nc != 1 && nc != 3) || n < (uint32_t)(6 + 3 * nc)) return THEMER_JPG_UNSUPPORTED;
    j->h = be16(s + 1);
    j->w = be16(s + 3);
    j->hmax = j->vmax = 1;
    for (int i = 0; i < nc; i++) {
        comp_t *c = &j->c[i];
        c->id = s[6 + 3 * i];
        c->h = s[7 + 3 * i] >> 4;
        c->v = s[7 + 3 * i] & 15;
        c->q = s[8 + 3 * i];
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4 || c->q > 3) return THEMER_JPG_UNSUPPORTED;
        if (nc == 1) c->h = c->v = 1;
        if (c->h > j->hmax) j->hmax = c->h;
        if (c->v > j->vmax) j->vmax = c->v;
    }
    j->mw = (j->w + 8u * j->hmax - 1) / (8u * j->hmax);
    j->mh = (j->h + 8u * j->vmax - 1) / (8u * j->vmax);
    for (int i = 0; i < nc; i++) {
        comp_t *c = &j->c[i];
        c->sw = j->mw * c->h;
        c->sh = j->mh * c->v;
        c->bw = ((j->w * c->h + j->hmax - 1) / j->hmax + 7) / 8;
        c->bh = ((j->h * c->v + j->vmax - 1) / j->vmax + 7) / 8;
        uint32_t blocks = c->sw * c->sh;
        uint32_t need = blocks * (uint32_t)(j->n * j->n) * 2u;
        uint32_t masks = j->progressive && j->n > 1 ? blocks * 8u : 0;
        uint32_t band = c->sw * j->n * c->v * j->n;
        uint32_t all = ((need + 3) & ~3u) + masks + band;
        if (all > 6u * 1024u * 1024u || hb_os_heap_largest() < all + 0x20000u) return THEMER_JPG_NO_MEMORY;
        uint8_t *m = (uint8_t *)hb_os_alloc(all);
        if (!m) return THEMER_JPG_NO_MEMORY;
        zero(m, all);
        c->coef = (int16_t *)m;
        c->nz = masks ? (uint32_t *)(m + ((need + 3) & ~3u)) : 0;
        c->band = m + ((need + 3) & ~3u) + masks;
        j->ncomp = i + 1;
    }
    return THEMER_JPG_OK;
}

int themer_jpg_decode(const uint8_t *f, uint32_t len, int n,
                  void (*row)(void *, const uint8_t *, uint32_t), void *user)
{
    themer_jpg_info_t info;
    int rc = themer_jpg_info(f, len, &info);
    if (rc) return rc;
    if (n != 1 && n != 2 && n != 4 && n != 8) return THEMER_JPG_UNSUPPORTED;
    jpg_t *j = (jpg_t *)hb_os_alloc(sizeof *j);
    if (!j) return THEMER_JPG_NO_MEMORY;
    zero(j, sizeof *j);
    j->f = f; j->len = len; j->n = n;

    uint32_t pos = 2;
    int scans = 0;
    int eoi = 0;
    rc = THEMER_JPG_OK;
    while (rc == THEMER_JPG_OK) {
        int m = next_marker(f, len, &pos);
        if (m < 0) break;
        if (m == 0xd9) { eoi = 1; break; }
        if (pos + 2 > len) break;
        uint32_t sl = be16(f + pos);
        if (sl < 2 || sl > len - pos) break;            /* cut short: show what there is */
        const uint8_t *s = f + pos + 2;
        uint32_t sn = sl - 2;
        pos += sl;
        if (m >= 0xc0 && m <= 0xc2) { j->progressive = m == 0xc2; rc = frame(j, s, sn); }
        else if (m == 0xdd && sn >= 2) j->restart = be16(s);
        else if (m == 0xdb) {
            while (sn) {
                int wide = s[0] >> 4, id = s[0] & 15;
                uint32_t need = 1u + (wide ? 128u : 64u);
                if (id > 3 || wide > 1 || sn < need) { rc = THEMER_JPG_BAD; break; }
                for (int k = 0; k < 64; k++)
                    j->qt[id][ZZ[k]] = (uint16_t)(wide ? be16(s + 1 + 2 * k) : s[1 + k]);
                s += need; sn -= need;
            }
        } else if (m == 0xc4) {
            while (sn >= 17) {
                int cls = s[0] >> 4, id = s[0] & 15, total = 0;
                for (int i = 0; i < 16; i++) total += s[1 + i];
                if (cls > 1 || id > 3 || total > 256 || sn < 17u + (uint32_t)total ||
                    !build_huff(cls ? &j->ac[id] : &j->dc[id], s + 1, s + 17, total)) { rc = THEMER_JPG_BAD; break; }
                s += 17 + total; sn -= 17 + (uint32_t)total;
            }
        } else if (m == 0xda) {
            if (!j->ncomp || ++scans > 64) { rc = THEMER_JPG_BAD; break; }
            j->pos = pos;
            rc = scan(j, s, sn);
            pos = j->pos;
        }
    }
    if (rc == THEMER_JPG_OK && (!j->ncomp || !scans || !eoi)) rc = THEMER_JPG_BAD;
    if (rc == THEMER_JPG_OK) {
        uint32_t outw = (j->w * (uint32_t)n + 7) / 8;
        int16_t *tab = (int16_t *)hb_os_alloc(64 * 2);
        uint8_t *rgba = (uint8_t *)hb_os_alloc(outw * 4);
        if (tab && rgba) {
            /* tab[x*8+u] = C(u) cos((2x+1) u pi / 2n) */
            for (int x = 0; x < n; x++)
                for (int u = 0; u < n; u++)
                    tab[x * 8 + u] = (int16_t)(u ? cos16((2 * x + 1) * u * (8 / n)) : 2896);
            render(j, tab, rgba, row, user);
        } else rc = THEMER_JPG_NO_MEMORY;
        if (tab) hb_os_free(tab);
        if (rgba) hb_os_free(rgba);
    }
    for (int i = 0; i < 3; i++) if (j->c[i].coef) hb_os_free(j->c[i].coef);
    hb_os_free(j);
    return rc;
}

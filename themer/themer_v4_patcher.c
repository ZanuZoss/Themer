/* Resident Automatic Patcher for Themer */

#include "hb_sdk.h"
#include "hb_heap.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "resident_extension.h"
#include "home_order_extension.h"

#define RESIDENT_PATH       "/Library/resident.hbapp"
#define BACKUP_PATH         "/Library/resident.hbapp.themer-v10.bak"
/* The resident before only the Home Screen add-on was added or updated */
#define HOME_BACKUP_PATH    "/Library/resident.hbapp.themer-home.bak"
#define MAX_RESIDENT_SPAN   (512u * 1024u)  /* the loader takes up to 1 MB */
#define HRL1_MAGIC          0x314c5248u
#define HBVR_MAGIC          0x52564248u
#define THEMER_BMH_TOTAL    (32u + 4u + 252u * 4u + 240u * 432u)
#define THEMER_FIRST_ID     0x0dad0151u
#define THEMER_GRAY_ID      0x0dad0310u
#define THEMER_GRAY_OFFSET  0x00ab4d34u
#define THEMER_BLACK_ID     0x0dad030fu
#define THEMER_BLACK_OFFSET 0x00a9b80cu
#define THEMER_DARK_ID      0x0dad02a7u
#define THEMER_DARK_OFFSET  0x002d416cu

enum {
    PATCH_ALREADY_PRESENT = 0,
    PATCH_INSTALLED = 1,
    PATCH_UNSUPPORTED = 2,
    PATCH_NO_MEMORY = 3,
    PATCH_IO_ERROR = 4
};

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static uint32_t fnv1a(const uint8_t *p, uint32_t n)
{
    uint32_t h = 0x811c9dc5u;
    while (n--) h = (h ^ *p++) * 0x01000193u;
    return h;
}

static bool contains_bytes(const uint8_t *p, uint32_t n,
                           const char *needle, uint32_t needle_n)
{
    if (needle_n > n) return false;
    for (uint32_t i = 0; i <= n - needle_n; ++i)
        if (memcmp(p + i, needle, needle_n) == 0) return true;
    return false;
}

static int32_t thumb_bl_target(const uint8_t *image, uint32_t off)
{
    uint16_t a = rd16(image + off), b = rd16(image + off + 2u);
    if ((a & 0xf800u) != 0xf000u || (b & 0xd000u) != 0xd000u)
        return -1;
    uint32_t s = (a >> 10) & 1u;
    uint32_t j1 = (b >> 13) & 1u, j2 = (b >> 11) & 1u;
    uint32_t i1 = (~(j1 ^ s)) & 1u, i2 = (~(j2 ^ s)) & 1u;
    uint32_t imm = (s << 24) | (i1 << 23) | (i2 << 22) |
                   ((uint32_t)(a & 0x03ffu) << 12) |
                   ((uint32_t)(b & 0x07ffu) << 1);
    int32_t delta = (int32_t)(imm << 7) >> 7;
    return (int32_t)(off + 4u) + delta;
}

static bool encode_thumb_bl(uint8_t *image, uint32_t off, uint32_t target)
{
    int32_t delta = (int32_t)target - (int32_t)(off + 4u);
    if ((delta & 1) || delta < -16777216 || delta > 16777214) return false;
    uint32_t imm = (uint32_t)delta & 0x01ffffffu;
    uint32_t s = (imm >> 24) & 1u;
    uint32_t i1 = (imm >> 23) & 1u, i2 = (imm >> 22) & 1u;
    uint32_t j1 = (~(i1 ^ s)) & 1u, j2 = (~(i2 ^ s)) & 1u;
    uint16_t a = (uint16_t)(0xf000u | (s << 10) | ((imm >> 12) & 0x03ffu));
    uint16_t b = (uint16_t)(0xd000u | (j1 << 13) | (j2 << 11) |
                            ((imm >> 1) & 0x07ffu));
    wr16(image + off, a);
    wr16(image + off + 2u, b);
    return true;
}

/* Find the unique resident app registration call. Its surrounding literal load
 * and result store sequence is an anchor; every other resident byte is kept */
static bool find_registration_call(const uint8_t *image, uint32_t image_n,
                                   uint32_t *call_off, uint32_t *target)
{
    uint32_t found = 0;
    for (uint32_t off = 2u; off + 8u <= image_n; off += 2u) {
        uint16_t before = rd16(image + off - 2u);
        uint16_t bl0 = rd16(image + off), bl1 = rd16(image + off + 2u);
        uint16_t after0 = rd16(image + off + 4u);
        uint16_t after1 = rd16(image + off + 6u);
        if ((before & 0xf800u) != 0x4800u || ((before >> 8) & 7u) != 3u ||
            (bl0 & 0xf800u) != 0xf000u || (bl1 & 0xd000u) != 0xd000u ||
            (after0 & 0xf800u) != 0x4800u || ((after0 >> 8) & 7u) != 3u ||
            after1 != 0x6018u)
            continue;
        int32_t dest = thumb_bl_target(image, off);
        if (dest < 0 || (uint32_t)dest >= image_n) continue;
        *call_off = off;
        *target = (uint32_t)dest;
        found++;
    }
    return found == 1u;
}

/* Earlier V4 bridges used a different restore helper and either lost their
 * marker or had an obsolete marker version. Recognize their exact bridge
 * instruction sequence so a later launch can upgrade it in place by append,
 * without stacking wrappers or losing the original call target */
static bool unwrap_legacy_themer_bridge(const uint8_t *image, uint32_t image_n,
                                        uint32_t wrapper, uint32_t *original)
{
    if (wrapper + 28u > image_n ||
        rd16(image + wrapper) != 0xb50fu ||
        rd16(image + wrapper + 6u) != 0xbc0fu ||
        rd16(image + wrapper + 12u) != 0xf8dfu ||
        rd16(image + wrapper + 14u) != 0xc008u ||
        rd16(image + wrapper + 16u) != 0xf8dcu ||
        rd16(image + wrapper + 18u) != 0xc000u ||
        rd16(image + wrapper + 20u) != 0x4760u)
        return false;

    uint32_t slot = rd32(image + wrapper + 24u);
    uint32_t slot_delta = slot - wrapper;
    if ((slot & 3u) || slot + 4u > image_n ||
        (slot_delta != 0x1208u && slot_delta != 0x1184u &&
         slot_delta != 0x117cu && slot_delta != 0x1234u &&
         slot_delta != 0x12a4u && slot_delta != 0x12ccu))
        return false;
    uint32_t target = rd32(image + slot);
    if (!(target & 1u) || (target & ~1u) >= image_n)
        return false;
    *original = target & ~1u;
    return true;
}

/* The slot through which an installed V10 bridge calls the registration it
 * replaced */
static bool find_themer_slot(const uint8_t *image, uint32_t image_n,
                             uint32_t wrapper, uint32_t *slot)
{
    if (wrapper < THEMER_EXTENSION_WRAPPER_OFFSET) return false;
    uint32_t start = wrapper - THEMER_EXTENSION_WRAPPER_OFFSET;
    uint32_t at = start + THEMER_EXTENSION_TARGET_SLOT_OFFSET;
    /* ldr.w ip, [pc, #24]; ldr.w ip, [ip]; blx ip; the literal is the slot */
    if ((at & 3u) || at + 4u > image_n || wrapper + 0x34u > image_n ||
        rd16(image + wrapper) != 0xb50fu ||
        rd32(image + wrapper + 0x14u) != 0xc018f8dfu ||
        rd32(image + wrapper + 0x18u) != 0xc000f8dcu ||
        rd16(image + wrapper + 0x1cu) != 0x47e0u ||
        rd32(image + wrapper + 0x30u) != at)
        return false;
    uint32_t target = rd32(image + at);
    if (!(target & 1u) || (target & ~1u) >= image_n) return false;
    *slot = at;
    return true;
}

/* The Home Screen add-on (home_order/) starts its record with this text, then
 * version, start and next: the registration call it replaced */
#define HOME_MARK     "THEMER_HOME_ORDER_RECORD"
#define HOME_MARK_N   24u
#define HOME_VERSION  (HOME_ORDER_RECORD_OFFSET + HOME_MARK_N)
#define HOME_START    (HOME_VERSION + 4u)
#define HOME_NEXT     (HOME_VERSION + 8u)

/* The one in use is the last one: an update is appended, too */
static bool find_home_record(const uint8_t *image, uint32_t image_n,
                             uint32_t *record)
{
    if (image_n < HOME_MARK_N + 12u) return false;
    for (uint32_t at = (image_n - HOME_MARK_N - 12u) & ~3u;; at -= 4u) {
        if (memcmp(image + at, HOME_MARK, HOME_MARK_N) == 0) {
            *record = at;
            return true;
        }
        if (!at) return false;
    }
}

/* Copy an add-on's image to `start`, and its relocations. The header and the
 * offsets were checked by extension_ok() */
static void place_extension(uint8_t *image, uint32_t start,
                            const uint8_t *extension, uint32_t *relocs)
{
    uint32_t image_n = rd32(extension + 8u), reloc_n = rd32(extension + 16u);
    memcpy(image + start, extension + 24u, image_n);
    for (uint32_t i = 0; i < reloc_n; ++i) {
        uint32_t off = rd32(extension + 24u + image_n + i * 4u);
        wr32(image + start + off, rd32(image + start + off) + start);
        relocs[i] = start + off;
    }
}

static bool extension_ok(const uint8_t *extension, uint32_t size)
{
    if (rd32(extension) != HRL1_MAGIC) return false;
    uint32_t image_n = rd32(extension + 8u), reloc_n = rd32(extension + 16u);
    if (!image_n || image_n > rd32(extension + 12u) || image_n > size - 24u ||
        reloc_n > (size - 24u - image_n) / 4u ||
        rd32(extension + 4u) >= image_n)
        return false;
    for (uint32_t i = 0; i < reloc_n; ++i)
        if (rd32(extension + 24u + image_n + i * 4u) + 4u > image_n)
            return false;
    return true;
}

static bool write_stream(const char *path, const uint8_t *data, uint32_t size)
{
    if (!hb_fs_stream_open(path)) return false;
    bool ok = true;
    for (uint32_t off = 0; off < size; off += 4096u) {
        uint32_t n = size - off;
        if (n > 4096u) n = 4096u;
        if (!hb_fs_stream_write(data + off, n)) { ok = false; break; }
    }
    bool closed = hb_fs_stream_close();
    return ok && closed && hb_fs_size(path) == size;
}

static int patch_resident(void)
{
    uint32_t resident_n = hb_fs_size(RESIDENT_PATH);
    if (resident_n < 28u || resident_n > 512u * 1024u)
        return PATCH_UNSUPPORTED;
    uint8_t *old = (uint8_t *)hb_os_alloc(resident_n);
    if (!old) return PATCH_NO_MEMORY;
    if (hb_fs_read_chunked(RESIDENT_PATH, old, resident_n) != resident_n) {
        hb_os_free(old);
        return PATCH_IO_ERROR;
    }

    if (rd32(old) != HRL1_MAGIC) { hb_os_free(old); return PATCH_UNSUPPORTED; }
    uint32_t old_image_n = rd32(old + 8u), old_span = rd32(old + 12u);
    uint32_t old_reloc_n = rd32(old + 16u);
    if (old_image_n < 4u || old_image_n > old_span || old_span > MAX_RESIDENT_SPAN ||
        old_reloc_n > 8192u || old_image_n > resident_n - 24u ||
        old_reloc_n > (resident_n - 24u - old_image_n) / 4u) {
        hb_os_free(old);
        return PATCH_UNSUPPORTED;
    }
    uint32_t body_n = 24u + old_image_n + old_reloc_n * 4u;
    uint32_t trailer_n = resident_n - body_n;
    if (trailer_n != 4u && trailer_n != 20u) {
        hb_os_free(old);
        return PATCH_UNSUPPORTED;
    }
    if (fnv1a(old, resident_n - 4u) != rd32(old + resident_n - 4u)) {
        hb_os_free(old);
        return PATCH_UNSUPPORTED;
    }
    if (trailer_n == 20u && rd32(old + body_n) != HBVR_MAGIC) {
        hb_os_free(old);
        return PATCH_UNSUPPORTED;
    }

    /* don't touse those V4-10, it's needed for testing on my side */
    const uint8_t *image = old + 24u;
    bool add_themer = !contains_bytes(image, old_image_n, "THEMER_V10_ICONS_10",
                       (uint32_t)(sizeof("THEMER_V10_ICONS_10") - 1u));
    bool upgrade_previous =
        contains_bytes(image, old_image_n, "THEMER_V4_RESTORE_4", 19u) ||
        contains_bytes(image, old_image_n, "THEMER_V5_RESTORE_5", 19u) ||
        contains_bytes(image, old_image_n, "THEMER_V6_RESTORE_6", 19u) ||
        contains_bytes(image, old_image_n, "THEMER_V7_RESTORE_7", 19u) ||
        contains_bytes(image, old_image_n, "THEMER_V8_RESTORE_8", 19u) ||
        contains_bytes(image, old_image_n, "THEMER_V9_RESTORE_9", 19u);
    if (contains_bytes(image, old_image_n, "WPBOOT  ", 8u) && !upgrade_previous)
        add_themer = false;

    uint32_t home_record = 0;
    bool has_home = find_home_record(image, old_image_n, &home_record);
    bool add_home = !has_home ||
        rd32(image + home_record + HOME_MARK_N) < HOME_ORDER_VERSION;
    if (!add_themer && !add_home) {
        hb_os_free(old);
        return PATCH_ALREADY_PRESENT;
    }

    uint32_t call_off = 0, original_target = 0;
    if (!find_registration_call(image, old_image_n, &call_off, &original_target)) {
        hb_os_free(old);
        return PATCH_UNSUPPORTED;
    }
    uint32_t unwrapped_target = 0;
    if (!add_themer) {
        /* The call goes to Themer's bridge, or straight to the original */
    } else if (upgrade_previous) {
        if (!unwrap_legacy_themer_bridge(image, old_image_n, original_target,
                                         &unwrapped_target)) {
            hb_os_free(old);
            return PATCH_UNSUPPORTED;
        }
        original_target = unwrapped_target;
    } else if (unwrap_legacy_themer_bridge(image, old_image_n, original_target,
                                           &unwrapped_target)) {
        original_target = unwrapped_target;
    }
    if (!extension_ok(themer_extension, THEMER_EXTENSION_SIZE) ||
        !extension_ok(home_order_extension, HOME_ORDER_SIZE)) {
        hb_os_free(old);
        return PATCH_UNSUPPORTED;
    }

    /* Layout of the new image: the old one unchanged, then what is missing.
     * The registration call ends up as: resident -> Themer's bridge -> Home
     * Screen add-on -> original */
    uint32_t themer_start = old_span, themer_reloc_n = 0;
    uint32_t new_image_n = old_image_n, new_span = old_span;
    if (add_themer) {
        new_image_n = themer_start + rd32(themer_extension + 8u);
        new_span = themer_start + rd32(themer_extension + 12u);
        themer_reloc_n = rd32(themer_extension + 16u) + 1u;
    }
    uint32_t home_start = (new_span + 15u) & ~15u, home_reloc_n = 0;
    if (add_home) {
        new_image_n = home_start + rd32(home_order_extension + 8u);
        new_span = home_start + rd32(home_order_extension + 12u);
        home_reloc_n = rd32(home_order_extension + 16u);
    }
    uint32_t new_reloc_n = old_reloc_n + themer_reloc_n + home_reloc_n;
    uint32_t new_trailer_n = 20u;
    uint32_t new_size = 24u + new_image_n + new_reloc_n * 4u + new_trailer_n;
    if (new_span > MAX_RESIDENT_SPAN || new_size > MAX_RESIDENT_SPAN) {
        hb_os_free(old);
        return PATCH_UNSUPPORTED;
    }

    /* Which existing pointer or call the Home Screen add-on takes over */
    uint32_t home_slot = 0;
    if (add_home) {
        if (has_home) {
            /* An update: find what calls the installed version */
            uint32_t start = rd32(image + home_record + HOME_MARK_N + 4u);
            uint32_t next = rd32(image + home_record + HOME_MARK_N + 8u);
            if (!(next & 1u) || (next & ~1u) >= old_image_n) {
                hb_os_free(old);
                return PATCH_UNSUPPORTED;
            }
            unwrapped_target = next & ~1u;
            if (original_target != (start & ~1u) &&
                (add_themer ||
                 !find_themer_slot(image, old_image_n, original_target, &home_slot) ||
                 rd32(image + home_slot) != start)) {
                hb_os_free(old);
                return PATCH_UNSUPPORTED;
            }
        } else {
            unwrapped_target = original_target;
            if (!add_themer &&
                find_themer_slot(image, old_image_n, original_target, &home_slot))
                unwrapped_target = rd32(image + home_slot) & ~1u;
        }
    }

    uint8_t *updated = (uint8_t *)hb_os_alloc(new_size);
    if (!updated) { hb_os_free(old); return PATCH_NO_MEMORY; }
    memset(updated, 0, new_size);
    memcpy(updated, old, 24u);
    memcpy(updated + 24u, image, old_image_n);

    uint8_t *updated_image = updated + 24u;
    uint8_t *relocs = updated + 24u + new_image_n;
    uint32_t *reloc_words = (uint32_t *)relocs;
    memcpy(relocs, old + 24u + old_image_n, old_reloc_n * 4u);
    bool connected = true;
    if (add_themer) {
        uint32_t slot = themer_start + THEMER_EXTENSION_TARGET_SLOT_OFFSET;
        place_extension(updated_image, themer_start, themer_extension,
                        reloc_words + old_reloc_n);
        connected = encode_thumb_bl(updated_image, call_off,
                                    themer_start + THEMER_EXTENSION_WRAPPER_OFFSET);
        wr32(updated_image + slot, original_target | 1u);
        reloc_words[old_reloc_n + themer_reloc_n - 1u] = slot;
        home_slot = slot;
    }
    if (add_home) {
        place_extension(updated_image, home_start, home_order_extension,
                        reloc_words + old_reloc_n + themer_reloc_n);
        uint32_t start = rd32(updated_image + home_start + HOME_START);
        wr32(updated_image + home_start + HOME_NEXT, unwrapped_target | 1u);
        if (home_slot)
            wr32(updated_image + home_slot, start);
        else
            connected = connected &&
                        encode_thumb_bl(updated_image, call_off, start & ~1u);
    }
    if (!connected) {
        hb_os_free(updated); hb_os_free(old); return PATCH_UNSUPPORTED;
    }

    /* Preserve prior resident metadata and append the checksum expected by the
     * NanoApps loader. Version stays unchanged: this is an additive extension */
    if (trailer_n == 20u)
        memcpy(relocs + new_reloc_n * 4u, old + body_n, trailer_n);
    else {
        wr32(relocs + new_reloc_n * 4u, HBVR_MAGIC);
        wr32(relocs + new_reloc_n * 4u + 4u, 2u);
        wr32(relocs + new_reloc_n * 4u + 8u, 0x01010002u);
        wr32(relocs + new_reloc_n * 4u + 12u, 0u);
    }
    wr32(updated + 8u, new_image_n);
    wr32(updated + 12u, new_span);
    wr32(updated + 16u, new_reloc_n);
    wr32(updated + new_size - 4u, fnv1a(updated, new_size - 4u));

    bool backed_up = hb_fs_write(add_themer ? BACKUP_PATH : HOME_BACKUP_PATH,
                                 old, resident_n);
    bool ok = backed_up && write_stream(RESIDENT_PATH, updated, new_size);
    /* Read it back over the copy in memory: its checksum is its last word */
    if (ok) ok = hb_fs_read_chunked(RESIDENT_PATH, updated, new_size) == new_size &&
                 fnv1a(updated, new_size - 4u) == rd32(updated + new_size - 4u);
    if (!ok) (void)write_stream(RESIDENT_PATH, old, resident_n);
    int result = ok ? PATCH_INSTALLED : PATCH_IO_ERROR;
    hb_os_free(updated);
    hb_os_free(old);
    return result;
}

void themer_v4_ensure_resident(void)
{
    int result = patch_resident();
    uint32_t detail = 0;
    if (result == PATCH_ALREADY_PRESENT) detail = 1u;
    else if (result == PATCH_INSTALLED) detail = 2u;
    else if (result == PATCH_UNSUPPORTED) detail = 3u;
    else if (result == PATCH_NO_MEMORY) detail = 4u;
    else detail = 5u;
    hb_trace_log("THEMERV10", detail, (uint32_t)result);
}

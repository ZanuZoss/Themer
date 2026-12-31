"""themer_v4_patcher.c, compiled for this computer and run on made-up and real residents.

    python3 themer/tests/test_patcher.py

RESIDENT_SAMPLES may name resident .hbapp files, separated by ":"; they are only read."""
import ctypes
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import unittest

THEMER = Path(__file__).resolve().parents[1]
SDK = THEMER.parent / "build-support/sdk"
PRESENT, INSTALLED, UNSUPPORTED, NO_MEMORY, IO_ERROR = range(5)
MARK = b"THEMER_HOME_ORDER_RECORD"
V10 = b"THEMER_V10_ICONS_10"
WRAPPER, SLOT = 0x8EC, 0x2700

SHIM = r"""
#include <stdlib.h>
#include <string.h>
#include "themer_v4_patcher.c"
typedef struct { char path[80]; uint8_t data[1 << 20]; uint32_t n; } file_t;
static file_t f[4];
int fail_writes, damage_writes, allocs_left = 100, live;       /* faults, counted down */
static file_t *at(const char *p)
{
    int i;
    for (i = 0; i < 3 && f[i].path[0] && strcmp(f[i].path, p); i++) {}
    strcpy(f[i].path, p);
    return &f[i];
}
void put(const char *p, const uint8_t *d, uint32_t n) { file_t *x = at(p); memcpy(x->data, d, n); x->n = n; }
uint32_t get(const char *p, uint8_t *d) { file_t *x = at(p); memcpy(d, x->data, x->n); return x->n; }
void reset(void) { memset(f, 0, sizeof f); }
uint32_t hb_fs_size(const char *p) { return at(p)->n; }
uint32_t hb_fs_read_chunked(const char *p, void *d, uint32_t n)
{ file_t *x = at(p); if (n > x->n) n = x->n; memcpy(d, x->data, n); return n; }
bool hb_fs_write(const char *p, const void *d, uint32_t n) { put(p, d, n); return true; }
static file_t *open_file;
bool hb_fs_stream_open(const char *p) { open_file = at(p); open_file->n = 0; return true; }
bool hb_fs_stream_write(const void *d, uint32_t n)
{
    if (fail_writes && open_file->n > 8192) { fail_writes--; return false; }
    memcpy(open_file->data + open_file->n, d, n); open_file->n += n; return true;
}
bool hb_fs_stream_close(void) { if (damage_writes) { damage_writes--; open_file->data[5000] ^= 1; } return true; }
void *hb_os_alloc(uint32_t n) { if (allocs_left-- <= 0) return 0; live++; return malloc(n); }
void hb_os_free(void *p) { live--; free(p); }
void hb_trace_log(const char *t, uint32_t a, uint32_t b) { (void)t; (void)a; (void)b; }
int run(void) { return patch_resident(); }
"""


def fnv(data):
    h = 0x811C9DC5
    for byte in data:
        h = (h ^ byte) * 0x01000193 & 0xFFFFFFFF
    return h


def parse(data):
    """The boot loader's checks."""
    magic, entry, size, span, count, align = struct.unpack_from("<6I", data)
    assert magic == 0x314C5248 and align in (1, 2, 4, 8, 16, 32) and size <= span <= 1 << 20 and entry < size
    body = 24 + size + 4 * count
    assert len(data) - body in (4, 20) and fnv(data[:-4]) == struct.unpack("<I", data[-4:])[0]
    relocs = struct.unpack_from(f"<{count}I", data, 24 + size)
    assert all(not r & 3 and r <= size - 4 for r in relocs)
    assert all(b >= a + 4 for a, b in zip(relocs, relocs[1:]))
    return dict(entry=entry, image=data[24:24 + size], span=span, relocs=relocs, align=align, trailer=data[body:-4])


def seal(image, span, entry, relocs, align=16):
    body = struct.pack("<6I", 0x314C5248, entry, len(image), span, len(relocs), align) + image + \
        struct.pack(f"<{len(relocs)}I", *relocs) + struct.pack("<4I", 0x52564248, 2, 0x01010002, 0x1234)
    return body + struct.pack("<I", fnv(body))


def bl(at, target):
    d = target - at - 4 & 0x1FFFFFF
    s = d >> 24
    return struct.pack("<HH", 0xF000 | s << 10 | d >> 12 & 0x3FF,
                       0xD000 | (~(d >> 23 & 1 ^ s) & 1) << 13 | (~(d >> 22 & 1 ^ s) & 1) << 11 | d >> 1 & 0x7FF)


def bl_target(image, at):
    a, b = struct.unpack_from("<HH", image, at)
    s = a >> 10 & 1
    d = s << 24 | (~(b >> 13 & 1 ^ s) & 1) << 23 | (~(b >> 11 & 1 ^ s) & 1) << 22 | (a & 0x3FF) << 12 | (b & 0x7FF) << 1
    return at + 4 + (d - (1 << 25) if s else d)


CALL, REGISTER = 0x202, 0x800


def made_up(size=4096, bss=904):
    image = bytearray(size)
    relocs = list(range(0x400, size - 4, 128))
    for r in relocs:
        struct.pack_into("<I", image, r, r // 2)
    image[CALL - 2:CALL + 8] = b"\x05\x4b" + bl(CALL, REGISTER) + b"\x05\x4b\x18\x60"
    return seal(bytes(image), size + bss, 0x100, relocs)


def find_call(image):
    return next(o for o in range(2, len(image) - 8, 2) if image[o - 1] == 0x4B and image[o + 5] == 0x4B and
                image[o + 6:o + 8] == b"\x18\x60" and image[o + 1] & 0xF8 == 0xF0 and image[o + 3] & 0xD0 == 0xD0 and
                0 <= bl_target(image, o) < len(image))


def word(image, at):
    return struct.unpack_from("<I", image, at)[0]


def chain(data):
    """What the registration call goes through: ["themer", "home v2", original offset]."""
    p = parse(data)
    image, relocs, steps = p["image"], set(p["relocs"]), []
    to = bl_target(image, find_call(image))
    while len(steps) < 5:
        records = [m.start() for m in re.finditer(MARK, image)]
        home = next((r for r in records if word(image, r + 28) == to | 1), None)
        if home is not None:
            assert {home + 28, home + 32} <= relocs
            steps.append("home v%d" % word(image, home + 24))
            to = word(image, home + 32) & ~1
        elif to >= WRAPPER and image[to:to + 2] == b"\x0f\xb5" and word(image, to + 0x30) == to - WRAPPER + SLOT:
            assert to - WRAPPER + SLOT in relocs and to + 0x30 in relocs
            steps.append("themer")
            to = word(image, to - WRAPPER + SLOT) & ~1
        else:
            return steps + [to]
    raise AssertionError(steps)


class PatcherTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lib = cls.build(2)
        cls.newer = cls.build(3)

    @classmethod
    def build(cls, version):
        folder = Path(cls.enterClassContext(tempfile.TemporaryDirectory()))
        header = (THEMER / "home_order_extension.h").read_text()
        current = int(re.search(r"HOME_ORDER_VERSION (\d+)u", header)[1])
        if version != current:
            values = [int(x, 16) for x in re.findall(r"0x[0-9a-f]{2}(?=,)", header)]
            values[24 + int(re.search(r"RECORD_OFFSET (\w+)u", header)[1], 16) + 24] = version
            header = re.sub(r"\{.*\}", "{" + ",".join(map(str, values)) + "}", header, flags=re.S)
            header = re.sub(r"HOME_ORDER_VERSION \d+u", f"HOME_ORDER_VERSION {version}u", header)
        (folder / "home_order_extension.h").write_text(header)
        for name in ("themer_v4_patcher.c", "resident_extension.h"):
            (folder / name).write_bytes((THEMER / name).read_bytes())
        (folder / "shim.c").write_text(SHIM)
        out = folder / "patcher.so"
        subprocess.run(["cc", "-shared", "-fPIC", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror", "-fsanitize=undefined",
                        "-fno-sanitize-recover=all", "-I", SDK, "-o", out, folder / "shim.c"], check=True)
        return ctypes.CDLL(str(out))

    def patch(self, data, lib=None, **faults):
        lib = lib or self.lib
        lib.reset()
        lib.put(b"/Library/resident.hbapp", data, len(data))
        for name in ("fail_writes", "damage_writes", "allocs_left"):
            ctypes.c_int.in_dll(lib, name).value = faults.get(name, 100 if name == "allocs_left" else 0)
        result = lib.run()
        self.assertEqual(ctypes.c_int.in_dll(lib, "live").value, 0)
        self.backup = [self.read(lib, p) for p in ("themer-v10", "themer-home")]
        return result, self.read(lib, None)

    @staticmethod
    def read(lib, name):
        buf = ctypes.create_string_buffer(1 << 20)
        n = lib.get(("/Library/resident.hbapp" + (f".{name}.bak" if name else "")).encode(), buf)
        return buf.raw[:n]

    def check_added(self, old, new):
        """Everything that was there is unchanged, except the one call or pointer."""
        a, b = parse(old), parse(new)
        self.assertEqual((a["entry"], a["align"], a["trailer"]), (b["entry"], b["align"], b["trailer"]))
        self.assertEqual(a["relocs"], b["relocs"][:len(a["relocs"])])
        self.assertFalse(any(b["image"][len(a["image"]):a["span"]]))
        changed = {i & ~3 for i, (x, y) in enumerate(zip(a["image"], b["image"])) if x != y}
        self.assertLessEqual(len(changed), 2)
        return a, b

    def test_fresh_resident_gets_both_in_one_write(self):
        old = made_up()
        result, new = self.patch(old)
        self.assertEqual(result, INSTALLED)
        self.check_added(old, new)
        self.assertEqual(chain(new), ["themer", "home v2", REGISTER])
        self.assertEqual(self.backup, [old, b""])
        self.assertEqual(self.patch(new), (PRESENT, new))

    def v10(self, old):
        """`old` with only Themer's own extension, as Themer without the Home Screen add-on installed it."""
        _, new = self.patch(old)
        p = parse(new)
        start = (parse(old)["span"] + 0x7650 + 15) & ~15
        image = bytearray(p["image"][:parse(old)["span"] + 0x2708])
        struct.pack_into("<I", image, parse(old)["span"] + SLOT, REGISTER | 1)
        return seal(bytes(image), parse(old)["span"] + 0x7650, p["entry"], [r for r in p["relocs"] if r < start], p["align"])

    def test_installed_v10_only_gets_the_home_add_on(self):
        old = self.v10(made_up())
        self.assertEqual(chain(old), ["themer", REGISTER])
        result, new = self.patch(old)
        self.assertEqual((result, chain(new)), (INSTALLED, ["themer", "home v2", REGISTER]))
        self.check_added(old, new)
        self.assertEqual(parse(new)["image"].count(V10), 1)
        self.assertEqual(self.backup, [b"", old])
        self.assertEqual(self.patch(new), (PRESENT, new))

    def test_resident_with_its_own_wallpaper_support(self):
        p = parse(made_up())
        old = seal(p["image"][:-16] + b"WPBOOT  " + bytes(8), p["span"], p["entry"], list(p["relocs"]))
        result, new = self.patch(old)
        self.assertEqual((result, chain(new)), (INSTALLED, ["home v2", REGISTER]))
        self.assertEqual(self.patch(new), (PRESENT, new))

    def test_update_replaces_the_installed_version(self):
        p = parse(made_up())
        own = seal(p["image"][:-16] + b"WPBOOT  " + bytes(8), p["span"], p["entry"], list(p["relocs"]))
        for old, before in ((made_up(), ["themer"]), (own, [])):
            _, first = self.patch(old)
            result, new = self.patch(first, self.newer)
            self.assertEqual((result, chain(new)), (INSTALLED, before + ["home v3", REGISTER]))
            self.check_added(first, new)
            self.assertEqual(self.patch(new, self.newer), (PRESENT, new))
            self.assertEqual(self.patch(new), (PRESENT, new))      # an older Themer leaves it

    def test_faults_leave_the_resident_as_it_was(self):
        old = made_up()
        self.assertEqual(self.patch(old, allocs_left=0), (NO_MEMORY, old))
        self.assertEqual(self.patch(old, allocs_left=1), (NO_MEMORY, old))
        self.assertEqual(self.patch(old, fail_writes=1), (IO_ERROR, old))
        self.assertEqual(self.patch(old, damage_writes=1), (IO_ERROR, old))
        for bad in (b"", old[:-1], old[:3000] + b"!" + old[3001:]):
            self.assertEqual(self.patch(bad), (UNSUPPORTED, bad))

    @unittest.skipUnless(os.environ.get("RESIDENT_SAMPLES"), "RESIDENT_SAMPLES not set")
    def test_real_residents(self):
        for path in os.environ["RESIDENT_SAMPLES"].split(":"):
            with self.subTest(path):
                old = Path(path).read_bytes()
                before = chain(old)
                result, new = self.patch(old)
                if len(before) >= 3 and before[-2].startswith("home v"):
                    want = before[:-2]             # this add-on is replaced in place
                else:
                    want = before[:-1] or ([] if b"WPBOOT  " in old else ["themer"])
                self.assertEqual(result, INSTALLED)
                self.assertEqual(chain(new), want + ["home v2", before[-1]])
                self.check_added(old, new)
                self.assertEqual(self.patch(new), (PRESENT, new))
                print(f"\n{path}: {before} -> {chain(new)}, {len(old)} -> {len(new)} bytes, span {parse(old)['span']} -> {parse(new)['span']}", end="")


if __name__ == "__main__":
    unittest.main()

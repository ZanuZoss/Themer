"""Themer itself, built for the nano and run in an emulator (pip install unicorn; arm-none-eabi-nm on the path).

    make -C themer && python3 themer/tests/test_app.py"""
from concurrent.futures import ProcessPoolExecutor
import os
from pathlib import Path
import struct
import unittest

from app_emulator import (CACHE, DEVICE, FB, FIRST, H, ICON, TABLE, TURNED_JPEG, W, ThemerApp, bmp, disk, png)

THEMER = Path(__file__).resolve().parents[1]
APP, ELF = (THEMER / "build" / n for n in ("themer.hbapp", "themer.reloc.elf"))
PREVIEWS = {"/Apps/Themer.nanoapp/Previews/" + p.name: p.read_bytes() for p in (THEMER / "bundle/Previews").iterdir()}
BUNDLE = {"/Apps/Themer.nanoapp/" + p.relative_to(THEMER / "bundle").as_posix(): p.read_bytes()
          for p in (THEMER / "bundle").rglob("*") if p.is_file()}
WALLS, ICONS = "/Data/Themer/Wallpapers/", "/Data/Themer/Icons/"
APPLIED = "/Data/Themer/applied.bmh"
KB = 1024
WALLPAPERS, APP_ICONS, COLORS, CREDITS, HIDE_APPS, BACK = \
    (120, 75), (120, 125), (120, 175), (120, 275), (120, 225), (30, 24)
CANCEL, APPLY, PACKS, RESET = (60, 407), (180, 407), (120, 18), (120, 76)
row = lambda i: (150, 139 + 63 * i)             # wallpaper list
pick = lambda i: (150, 135 + 55 * i)            # icon list


def picture(w, h):
    return lambda x, y: ((x * 5 + y) & 255, (y * 3) & 255, (x ^ y) & 255)


SCENES = {"wallpapers": [WALLPAPERS, row(0), CANCEL, row(1), CANCEL, row(2), APPLY], "icons": [APP_ICONS, PACKS, pick(0), APPLY, (60, 90)]}


def refuse_nth(job):
    """One scene with its n-th allocation refused: None, or what went wrong. For n = 0, the number of allocations."""
    name, nth = job
    AppTests.setUpClass()
    test = AppTests()
    files = test.only(a_png=png(60, 108, lambda x, y: bytes((x, y, 9)), 2), b_bmp=bmp(60, 108, picture(60, 108)),
                      c_jpg=TURNED_JPEG)
    files[ICONS + "Pack/Music.png"] = png(40, 40, lambda x, y: bytes((x, y, 9, 255)))
    m, seen = test.start(files), []

    def refuse(n):
        seen.append(n)
        return len(seen) == nth
    m.refuse = refuse
    try:
        for x, y in SCENES[name]:
            m.tap(x, y, settle=2)
        lost = m.quit()
    except Exception as error:
        return repr(error)
    return len(seen) if not nth else f"lost {lost}" if lost else None


class AppTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app, cls.disk = APP.read_bytes(), {**disk(), **BUNDLE}

    def start(self, files=None, **k):
        return ThemerApp(self.app, dict(self.disk) if files is None else files, elf=ELF, **k)

    def only(self, **walls):
        files = {p: d for p, d in self.disk.items() if not p.startswith((WALLS, ICONS))}
        files.update({WALLS + n.replace("_", "."): d for n, d in walls.items()})
        return files

    def go(self, m, *points):
        for p in points:
            m.tap(*p, settle=6)

    def test_opens_in_little_memory(self):
        self.assertLess(struct.unpack_from("<6I", self.app)[3], 480 * KB)
        m = self.start(heap=1536 * KB)
        home = m.look()
        self.go(m, WALLPAPERS, row(2), CANCEL, BACK, APP_ICONS, CANCEL, COLORS, BACK)
        self.assertEqual((m.failures, m.look()), ([], home))
        self.assertEqual(m.quit(), {})

    def test_screens_give_their_memory_back(self):
        m = self.start(self.only(a_bmp=self.disk[WALLS + "A screen.bmp"]))
        image = m.heap_now()
        self.go(m, WALLPAPERS)
        thumbnails = m.heap_now() - image
        self.assertLess(thumbnails, 6 * KB)
        self.go(m, row(0))
        self.assertLess(m.heap_now() - image, 330 * KB)
        self.go(m, CANCEL)
        self.assertEqual(m.heap_now() - image, thumbnails)
        self.go(m, BACK)
        self.assertEqual(m.heap_now(), image)
        self.go(m, APP_ICONS)
        # The icon screen keeps one pre-rendered neighbouring page so that a
        # swipe does not have to decode six icons before it can start.
        self.assertLess(m.heap_now() - image, 380 * KB)
        m.drag(200, 200, 60, 200, 3, 10)
        self.go(m, CANCEL)
        self.assertEqual(m.heap_now(), image)
        shown = m.look()
        m.drag(200, 100, 60, 100, 3, 10)        # gap between buttons; the icon swipe handler stays on the screen object
        self.assertEqual((m.look(), m.heap_now()), (shown, image))

    def test_quitting_leaks_nothing(self):
        for name, points in (("list", [WALLPAPERS]), ("preview", [WALLPAPERS, row(3)]), ("icons", [APP_ICONS]),
                             ("picker", [APP_ICONS, (60, 90)]), ("home", [])):
            with self.subTest(name):
                m = self.start()
                self.go(m, *points)
                self.assertEqual(m.quit(), {})

    def pixels(self, m):
        data = m.screen()
        return lambda x, y: tuple(reversed(data[(y * W + x) * 4:(y * W + x) * 4 + 3]))

    def test_preview_shows_the_picture(self):
        draw = picture(W, H)
        rgb = lambda x, y: bytes(draw(x, y))
        for name, data in (("bottom up", bmp(W, H, draw)), ("top down", bmp(W, H, draw, 32, True)), ("png", png(W, H, rgb, 2)),
                           ("split png", png(W, H, rgb, 2, idat=100)), ("interlaced", png(W, H, rgb, 2, True))):
            with self.subTest(name):
                m = self.start(self.only(**{"a_png" if "p" == name[-3:][0] or "inter" in name else "a_bmp": data}))
                self.go(m, WALLPAPERS, row(0))
                at = self.pixels(m)
                for y in range(35, 370, 7):
                    for x in range(0, W, 3):
                        self.assertEqual(at(x, y), draw(x, y), (x, y))

    def test_turned_jpeg_is_shown_upright(self):
        m = self.start(self.only(a_jpg=TURNED_JPEG))
        image = m.heap_now()
        self.go(m, WALLPAPERS, row(0))
        at = self.pixels(m)
        for (x, y), want in (((20, 60), (250, 0, 0)), ((220, 180), (250, 0, 0)), ((20, 260), (0, 0, 250)),
                             ((220, 360), (0, 0, 250))):
            self.assertTrue(all(abs(a - b) <= 4 for a, b in zip(at(x, y), want)), ((x, y), at(x, y)))
        self.go(m, CANCEL, BACK)
        self.assertEqual((m.heap_now(), m.failures), (image, []))
        self.assertEqual(m.quit(), {})

    def test_apply_and_undo(self):
        m = self.start()
        before = bytes(m.uc.mem_read(TABLE, 24 * 0x200))
        self.go(m, WALLPAPERS, row(2), APPLY)
        saved = m.files[APPLIED]
        self.assertEqual(struct.unpack_from("<H", saved), (0x64,))
        id = 0x0DAD02A7 + m.color
        pointer, offset, size, count = struct.unpack("<4I", m.uc.mem_read(TABLE + 24 * (id - FIRST), 16))
        self.assertEqual((offset, size, count), (0, len(saved), 0x10000))
        self.assertEqual(bytes(m.uc.mem_read(pointer + 28, size - 28)), saved[28:])
        self.go(m, RESET)
        self.assertEqual(bytes(m.uc.mem_read(TABLE, 24 * 0x200)), before)
        self.assertNotIn(APPLIED, m.files)

    def test_icon_pack(self):
        m = self.start()
        self.go(m, APP_ICONS, PACKS, pick(1), APPLY)
        saved = {p.rsplit("/", 1)[1] for p in m.files if "/Settings/Icons/" in p and p[-1] != "/"}
        self.assertEqual(saved, {"N0dad029a.bmh", "N0dad029c.bmh", "N0dad02a1.bmh", "A-hb.alpha.bmh", "A-hb.bravo.bmh",
                                 "A-hb.foxtrot.bmh"})
        self.assertTrue(all(len(d) == ICON for p, d in m.files.items() if "/Settings/Icons/" in p and p[-1] != "/"))
        self.assertEqual(m.quit(), {})

    def test_long_lists_fit_the_widget_pool(self):
        name, wide = "Wide Name mW" * 7, bmp(24, 43, picture(24, 43))
        files = self.only(**{f"{i:02} {name}_bmp": wide for i in range(40)})
        disc = png(40, 40, lambda x, y: bytes((x * 6, y * 6, 9, 255)))
        files.update({ICONS + f"{i:02} {name}.png": disc for i in range(70)})
        m = self.start(files)
        for point, back in ((WALLPAPERS, BACK), (APP_ICONS, None), ((60, 90), None)):
            self.go(m, point)
            used, largest, size = m.pool()
            self.assertGreater(largest, size // 3, (used, largest))
            m.drag(120, 400, 120, 130, 4, 6)
            if back:
                self.go(m, back)

    def test_any_allocation_may_fail(self):
        """Refuses the n-th allocation, then goes on using Themer: every 8th n, or with THEMER_ALL=1 all (minutes)."""
        jobs = []
        for name in SCENES:
            jobs += [(name, n) for n in range(1, refuse_nth((name, 0)) + 1, 1 if os.environ.get("THEMER_ALL") else 8)]
        with ProcessPoolExecutor() as pool:
            for job, problem in zip(jobs, pool.map(refuse_nth, jobs)):
                with self.subTest(job):
                    self.assertIsNone(problem)

    def test_no_memory_at_all(self):
        m = self.start()
        m.refuse = lambda n: True
        self.go(m, APP_ICONS)
        self.go(m, WALLPAPERS, row(2), CANCEL, BACK)
        m.refuse = None
        self.go(m, WALLPAPERS)
        fresh = self.start()
        self.go(fresh, WALLPAPERS)
        self.assertEqual(m.look(), fresh.look())

    def test_missing_previews(self):
        m = self.start({p: d for p, d in self.disk.items() if p not in PREVIEWS})
        self.go(m, APP_ICONS, CANCEL)
        self.assertEqual(m.quit(), {})


if __name__ == "__main__":
    unittest.main()

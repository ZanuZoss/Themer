"""Regression checks specific to the V6 memory work.

Run after building V6:

    python3 themer/tests/test_v6_regressions.py
"""
import unittest

import app_emulator as _emulator
import test_app as _test_app


class V6RegressionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        _test_app.AppTests.setUpClass()
        cls.helper = _test_app.AppTests()

    def start(self, files):
        return self.helper.start(files)

    def go(self, app, *points):
        for point in points:
            app.tap(*point, settle=6)

    def test_empty_folder_does_not_keep_previous_thumbnails(self):
        """Leaving a non-empty folder must not orphan its thumbnail block."""
        files = self.helper.only(a_bmp=self.helper.disk[_test_app.WALLS + "A screen.bmp"])
        files[_test_app.WALLS + "Empty/.keep"] = b""
        app = self.start(files)
        base = app.heap_now()

        self.go(app, _test_app.WALLPAPERS)
        root = app.heap_now()
        self.assertGreater(root, base, "the root list did not allocate thumbnails")

        self.go(app, _test_app.row(0))  # folders sort before files, so this opens Empty
        self.assertEqual(app.heap_now(), base)

        self.go(app, _test_app.BACK)
        self.assertEqual(app.heap_now(), root)
        self.assertEqual(app.quit(), {})

    def test_repeated_relaunch_does_not_grow_the_heap(self):
        """The V6 app block is small enough to fit and leaves nothing behind."""
        app = _emulator.ThemerApp(self.helper.app, dict(self.helper.disk),
                                  elf=str(_test_app.ELF))
        home = app.look()
        used = app.heap_now()
        for cycle in range(10):
            self.assertEqual(app.quit(), {}, cycle)
            app.launch()
            self.assertEqual(app.look(), home, cycle)
            self.assertEqual(app.heap_now(), used, cycle)

    def test_credits_screen_opens_and_returns_home(self):
        app = self.helper.start()
        home = app.look()
        self.go(app, _test_app.CREDITS)
        self.assertNotEqual(app.look(), home)
        self.go(app, _test_app.BACK)
        self.assertEqual(app.look(), home)
        self.assertEqual(app.quit(), {})

    def test_long_credits_list_scrolls(self):
        files = dict(self.helper.disk)
        files["/Apps/Themer.nanoapp/credits.txt"] = (
            "\n\n".join(f"Contributor {i:02}\nHelped with Themer feature {i:02}"
                        for i in range(30))).encode()
        app = self.helper.start(files)
        self.go(app, _test_app.CREDITS)
        before = app.look()
        app.drag(120, 330, 120, 130, 8, 12)
        self.assertNotEqual(app.look(), before)
        self.assertEqual(app.failures, [])
        self.go(app, _test_app.BACK)
        self.assertEqual(app.quit(), {})

    def test_icon_page_swipe_changes_page_and_returns(self):
        app = self.helper.start()
        self.go(app, _test_app.APP_ICONS)
        first = app.look()
        app.drag(220, 200, 20, 200, 5, 20)
        self.assertNotEqual(app.look(), first)
        app.drag(20, 200, 220, 200, 5, 20)
        self.assertEqual(app.look(), first)
        self.assertEqual(app.failures, [])
        self.assertEqual(app.quit(), {})

    def test_neighbouring_icon_page_is_prefetched(self):
        app = self.helper.start()
        self.go(app, _test_app.APP_ICONS)
        app.frames(25)                    # let the idle prefetch timer run
        opens = []
        original = app.table[0x084137A8]

        def count_open(o, path, readonly, volume):
            name = app.text(path)
            if "/Data/Themer/Settings/Icons/" in name or "/Apps/" in name:
                opens.append(name)
            return original(o, path, readonly, volume)

        app.table[0x084137A8] = count_open
        app.drag(220, 200, 20, 200, 5, 0)
        self.assertEqual(opens, [])
        app.quit()

    def test_hide_apps_screen_hides_and_shows_an_app(self):
        app = self.helper.start()
        home = app.look()
        self.go(app, _test_app.HIDE_APPS)
        self.assertNotEqual(app.look(), home)
        app.tap(120, 136, settle=8)       # first row in the visibility list
        self.assertEqual(len(app.hide_calls), 1)
        hidden = app.files.get("/Data/Themer/Settings/hidden_apps.txt", b"")
        self.assertIn(b"|", hidden)
        self.assertNotIn(b"hb.themer", hidden)
        # Leave and re-enter Themer. A hidden app must still be on the list so
        # it can be shown again.
        self.go(app, _test_app.BACK)
        self.go(app, _test_app.HIDE_APPS)
        app.tap(120, 136, settle=8)       # now the same row shows it again
        self.assertEqual(len(app.show_calls), 1)
        self.assertEqual(len(app.hide_calls), 1)
        self.assertFalse(app.files.get("/Data/Themer/Settings/hidden_apps.txt"))
        app.tap(120, 136, settle=8)       # hide it once more to exercise Show All
        self.assertEqual(len(app.hide_calls), 2)
        app.tap(120, 89, settle=8)
        self.assertEqual(len(app.show_calls), 2)
        self.assertFalse(app.files.get("/Data/Themer/Settings/hidden_apps.txt"))
        self.assertEqual(app.quit(), {})


if __name__ == "__main__":
    unittest.main()

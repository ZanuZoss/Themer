"""Regression checks for JPEG wallpapers and icons."""
import unittest

import test_app as _test_app
from test_app import TURNED_JPEG


def _open(app):
    """Open the only wallpaper and return the preview screen fingerprint."""
    for point in (_test_app.WALLPAPERS, _test_app.row(0)):
        app.tap(*point, settle=8)
    result = app.look()
    app.quit()
    return result


class JpegTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        _test_app.AppTests.setUpClass()
        cls.helper = _test_app.AppTests()

    def render(self, data):
        return _open(self.helper.start(self.helper.only(a_jpg=data)))

    def test_jpeg_header_after_more_than_256kb_is_accepted(self):
        """Large EXIF/ICC/comment blocks must not hide the frame header."""
        sof = TURNED_JPEG.index(b"\xff\xc0")
        comment = b"\xff\xfe" + (60000).to_bytes(2, "big") + b"X" * 59998
        padded = TURNED_JPEG[:sof] + comment * 5 + TURNED_JPEG[sof:]
        self.assertGreater(len(comment) * 5 + sof, 256 * 1024)
        self.assertEqual(self.render(padded), self.render(TURNED_JPEG))

    def test_truncated_jpeg_is_not_shown_as_a_picture(self):
        error_screen = self.render(b"\xff\xd8" + b"\0" * 100)
        self.assertEqual(self.render(TURNED_JPEG[:-10]), error_screen)

    def jpeg_icon_files(self):
        files = {p: d for p, d in self.helper.disk.items()
                 if not p.startswith(_test_app.ICONS)}
        files[_test_app.ICONS + "Picture.jpg"] = TURNED_JPEG
        return files

    def test_jpeg_icon_can_be_selected_and_applied(self):
        app = self.helper.start(self.jpeg_icon_files())
        for point in (_test_app.APP_ICONS, (60, 90), _test_app.pick(0), _test_app.APPLY):
            app.tap(*point, settle=6)
        self.assertEqual(app.failures, [])
        saved = [p for p in app.files
                 if p.startswith(_test_app.ICONS.rsplit("/", 2)[0] + "/Settings/Icons/")
                 and p.endswith(".bmh")]
        self.assertEqual(len(saved), 1)
        data = app.files[saved[0]]
        self.assertEqual(len(data), _test_app.ICON)

        def pixel(x, y):
            return data[32 + (y * 112 + x) * 4:32 + (y * 112 + x) * 4 + 4]

        self.assertLess(pixel(56, 20)[0], 10)   # red is B,G,R,A in the icon cache
        self.assertGreater(pixel(56, 20)[2], 245)
        self.assertGreater(pixel(56, 90)[0], 245)
        self.assertLess(pixel(56, 90)[2], 10)
        self.assertEqual(pixel(5, 56), b"\0\0\0\0")
        self.assertEqual(app.quit(), {})

    def test_jpeg_icon_picker_thumbnail_keeps_original_colours(self):
        app = self.helper.start(self.jpeg_icon_files())
        for point in (_test_app.APP_ICONS, (60, 90)):
            app.tap(*point, settle=6)
        screen = app.screen()

        def pixel(x, y):
            return tuple(reversed(screen[(y * _test_app.W + x) * 4:
                                         (y * _test_app.W + x) * 4 + 3]))

        self.assertGreater(pixel(45, 125)[0], 245)  # red is on top
        self.assertLess(pixel(45, 125)[2], 10)
        self.assertGreater(pixel(45, 144)[2], 245)  # blue is below
        self.assertLess(pixel(45, 144)[0], 10)
        self.assertEqual((app.failures, app.quit()), ([], {}))

    def test_jpeg_in_icon_pack_is_batched(self):
        files = dict(self.helper.disk)
        del files[_test_app.ICONS + "Pack/Music.png"]
        files[_test_app.ICONS + "Pack/Music.jpg"] = TURNED_JPEG
        app = self.helper.start(files)
        for point in (_test_app.APP_ICONS, _test_app.PACKS, _test_app.pick(1), _test_app.APPLY):
            app.tap(*point, settle=6)
        saved = {p.rsplit("/", 1)[1] for p in app.files
                 if "/Settings/Icons/" in p and p.endswith(".bmh")}
        self.assertIn("N0dad029a.bmh", saved)
        self.assertEqual(app.failures, [])
        self.assertEqual(app.quit(), {})


if __name__ == "__main__":
    unittest.main()

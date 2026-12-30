"""The Home Screen add-on (home_order/), its ARM code run over several power cycles on a simulated iPod.

    python3 themer/tests/test_home_order.py        needs unicorn, and "make -C themer/home_order" first"""
from pathlib import Path
import re
import struct
import unittest

from unicorn.arm_const import UC_ARM_REG_LR as LR, UC_ARM_REG_SP

from fake_ipod import DEVICE, MODEL, STOCK, VTABLE, Ipod, PowerLoss, pages_of, plist

THEMER = Path(__file__).resolve().parents[1]
BLOB = (THEMER / "home_order/build/home_order.hbapp").read_bytes()
MARK = b"THEMER_HOME_ORDER_RECORD"
BASE, REGISTER, ALLOC, TRACE = 0x0B500000, 0x08100000, 0x08100100, 0x08100200
SETTINGS = "/Data/Themer/Settings/"
SAVED, COPY, APPS = SETTINGS + "home_order.plist", SETTINGS + "home_order.bak", SETTINGS + "apps.txt"
DEFAULT = "/Data/HomeSnapshots/default.txt"


class Resident(Ipod):
    """Stands in for NanoApps: registers what is in /Apps, and optionally Layouts' restore service."""

    def __init__(self, files, layouts=False, **options):
        super().__init__(files, **options)
        self.table.update({REGISTER: self.register, 0x08100300: self.after_add, TRACE: self.trace,
                           0x08101000: self.service_save})
        self.layouts, self.suppress, self.extra, self.traces = layouts, False, [], {}
        if layouts:
            self.word(VTABLE + 0x170, 0x08101001)
            self.word(VTABLE + 0x174, 0x08101101)
        head = self.load(BLOB, BASE)
        at = BLOB[24:24 + head[2]].index(MARK)
        self.start = self.word(BASE + at + 28)
        self.word(BASE + at + 32, REGISTER | 1)

    def service_save(self, *_):
        return 1 if self.suppress else self.h_save()

    def trace(self, tag, a, b, *_):
        self.traces[self.text(tag)] = (a, b)
        return 0

    def apps(self):
        out = []
        for path, data in sorted(self.files.items(), key=lambda x: x[0].lower()):
            m = re.fullmatch(r"/Apps/[^/]+\.nanoapp/manifest\.napp", path)
            if m and b"BAD" not in data:
                out.append(data.split(b"\0")[1].decode())
        return out + self.extra

    def boot(self):
        ids = self.apps()
        head, body = struct.pack("<3I", HBPK, 1, len(ids)), b""
        offsets = []
        for i in ids:
            offsets.append(12 + 4 * len(ids) + len(body))
            item = bytearray(BUNDLE_SIZE)
            struct.pack_into("<I", item, 0, HBAP)
            struct.pack_into("<I", item, SBID_OFF, BUNDLE_SIZE)
            body += bytes(item) + i.encode().ljust(32, b"\0")
        self.pack = self.place(head + struct.pack(f"<{len(ids)}I", *offsets) + body)
        self.queue = list(ids)
        before = len(self.blocks)
        if self.layouts and self.files.get(DEFAULT, b"")[:1] == b"S":
            self.suppress = True
        self.args = (self.pack, ALLOC | 1, TRACE | 1, 0x0BD00000, 64, 0x111, 0x222, 1, 0x333)
        self.result = self.call(self.start & ~1, *self.args)
        assert len(self.blocks) == before, "leaked memory"
        assert self.strings == 0, "leaked strings"
        assert not [o for o in self.open.values() if isinstance(o, list) and len(o) == 4 and isinstance(o[3], bytearray)]
        if self.suppress:       # the service restores its layout now, and allows saves again later
            chosen = pages_of(self.files["/Data/HomeSnapshots/S001/IconState.plist"])
            have = [i for p in chosen for i in p]
            now = [i for p in chosen for i in p if i in self.known] + [i for p in self.pages for i in p if i not in have]
            self.pages = [now[i:i + 6] for i in range(0, len(now), 6)]
            self.h_save()
            self.save()
            self.suppress = False
        return self

    def register(self, pack, alloc, trace, apps):
        sp = self.uc.reg_read(UC_ARM_REG_SP)
        got = (pack, alloc, trace, apps, *(self.word(sp + 4 * i) for i in range(5)))
        assert got == self.args, got
        self.lr = self.uc.reg_read(LR)
        return self.after_add()

    def after_add(self, *_):
        if not self.queue:
            self.uc.reg_write(LR, self.lr)
            return len(self.apps())
        name = self.queue.pop(0)
        if name not in getattr(self, "refuse", ()):
            self.add(name)
        self.uc.reg_write(LR, 0x08100301)
        self.jump(self.word(VTABLE + 0x170), MODEL)     # the Home Screen saves after every item
        return None

    def arrange(self, *pages):
        assert sorted(i for p in pages for i in p) == sorted(i for p in self.pages for i in p)
        self.pages = [list(p) for p in pages]
        self.model_pages()
        self.save()
        return self


_h = (THEMER.parent / "build-support/sdk/hb_app_bundle.h").read_text()
_struct = re.search(r"typedef struct \{([^}]*)\} hb_app_bundle_t;", re.sub(r"/\*.*?\*/", "", _h, flags=re.S))[1]
_fields, _at = {}, 0
for _type, _names in re.findall(r"(u?int\d+_t)\s+([^;]+);", _struct):
    _size = int(re.search(r"\d+", _type)[0]) // 8
    for _name in _names.split(","):
        _at = (_at + _size - 1) & -_size
        _fields[_name.strip()] = _at
        _at += _size
SBID_OFF, BUNDLE_SIZE = _fields["sbid_off"], (_at + 3) & ~3
HBPK = int(re.search(r"HB_APP_PACK_MAGIC\s+(0x[0-9a-fA-F]+)", _h)[1], 16)
HBAP = int(re.search(r"HB_APP_BUNDLE_MAGIC\s+(0x[0-9a-fA-F]+)", _h)[1], 16)

SYS = ["SBMusic", "SBPhotos", "SBRadio", "SBFitness", "SBClocks", "SBSettings"]
A = ["hb.a", "hb.b", "hb.c", "hb.d"]
MINE = [["hb.d", "SBMusic", "hb.b", "SBClocks", "SBRadio", "hb.a"], ["SBPhotos", "hb.c", "SBFitness"], ["SBSettings"]]


def install(files, *ids, data=b"ok"):
    for i in ids:
        files[f"/Apps/{i[3:].title()}.nanoapp/manifest.napp"] = b"HBNP\0" + i.encode() + b"\0" + data
        files[f"/Apps/{i[3:].title()}.nanoapp/app.hbapp"] = b"x"


def uninstall(files, *ids):
    for i in ids:
        for p in [p for p in files if p.startswith(f"/Apps/{i[3:].title()}.nanoapp/")]:
            del files[p]


class Case(unittest.TestCase):
    def setUp(self):
        self.files = {DEVICE: plist([["SBMusic", "SBPhotos", "SBRadio", "SBFitness", "SBClocks", "SBSettings"], A]),
                      "/Data/Themer/Icons/pack.png": b"p", SETTINGS + "selection.txt": b"s"}
        install(self.files, *A)


class OrderTests(Case):
    def test_embedded_copy_is_the_built_one(self):
        header = (THEMER / "home_order_extension.h").read_text()
        self.assertEqual(bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})(?=,)", header)), BLOB)

    def test_the_problem_without_the_add_on(self):
        self.files[DEVICE] = plist(MINE)
        ipod = Resident(self.files)
        ipod.start = REGISTER
        ipod.boot()
        self.assertNotEqual(ipod.pages, MINE)
        self.assertNotEqual(pages_of(self.files[DEVICE]), MINE)

    def test_arrangement_survives_power_cycles(self):
        first = Resident(self.files).boot()
        self.assertEqual(first.pages, [SYS, A])                 # as it was before the add-on
        first.arrange(*MINE)
        self.assertEqual(pages_of(self.files[SAVED]), MINE)
        for _ in range(3):
            ipod = Resident(self.files).boot()
            self.assertEqual((ipod.pages, pages_of(self.files[DEVICE]), ipod.result), (MINE, MINE, 4))
            self.assertTrue(ipod.rebuilt)
            self.assertEqual(ipod.saves, 1)                     # not once per app
        again = [["SBSettings"], *MINE[:2]]
        ipod.arrange(*again)
        self.assertEqual(Resident(self.files).boot().pages, again)

    def test_first_start_keeps_the_order_the_ipod_had(self):
        self.files[DEVICE] = plist(MINE)
        self.assertEqual(Resident(self.files).boot().pages, MINE)
        self.assertEqual(pages_of(self.files[SAVED]), MINE)

    def test_a_start_without_nanoapps_does_not_lose_it(self):
        Resident(self.files).boot().arrange(*MINE)
        plain = Ipod(self.files)
        plain.h_save()
        self.assertNotIn(b"hb.", self.files[DEVICE])
        self.assertEqual(Resident(self.files).boot().pages, MINE)

    def test_deleted_apps_close_the_gap_and_new_ones_go_last(self):
        Resident(self.files).boot().arrange(*MINE)
        uninstall(self.files, "hb.b")
        install(self.files, "hb.0new", "hb.zoo")
        want = [["hb.d", "SBMusic", "SBClocks", "SBRadio", "hb.a", "SBPhotos"],
                ["hb.c", "SBFitness", "SBSettings", "hb.0new", "hb.zoo"]]
        for _ in range(2):
            self.assertEqual(Resident(self.files).boot().pages, want)

    def test_new_apps_fill_the_last_page_then_start_another(self):
        Resident(self.files).boot().arrange(*MINE)
        new = [f"hb.n{i}" for i in range(7)]
        install(self.files, *new)
        self.assertEqual(Resident(self.files).boot().pages, MINE[:2] + [["SBSettings"] + new[:5], new[5:]])

    def test_full_last_page(self):
        full = [["SBMusic", "SBPhotos", "SBRadio", "SBFitness"], ["SBClocks", "SBSettings", *A]]
        Resident(self.files).boot().arrange(*full)
        install(self.files, "hb.x")
        self.assertEqual(Resident(self.files).boot().pages, full + [["hb.x"]])

    def test_app_the_home_screen_refuses(self):
        Resident(self.files).boot().arrange(*MINE)
        ipod = Resident(self.files)
        ipod.refuse = {"hb.c"}
        self.assertEqual(ipod.boot().pages, [["hb.d", "SBMusic", "hb.b", "SBClocks", "SBRadio", "hb.a"],
                                             ["SBPhotos", "SBFitness", "SBSettings"]])

    def test_power_loss_at_any_write(self):
        Resident(self.files).boot().arrange(*MINE)
        after = [MINE[2], MINE[0], MINE[1]]
        for step in range(6):
            files = dict(self.files)
            ipod = Resident(files).boot()
            ipod.power = step
            try:
                ipod.arrange(*after)
            except PowerLoss:
                pass
            if step == 0:       # the iPod's own file is damaged; it starts over with its default
                files[DEVICE] = plist([SYS])
            self.assertIn(Resident(files).boot().pages, (MINE, after), step)
            files = dict(self.files)
            ipod = Resident(files)
            ipod.power = step
            try:
                ipod.boot()
            except PowerLoss:
                if step == 0 or files[DEVICE][-8:] != b"</plist>":
                    files[DEVICE] = plist([SYS])
            self.assertEqual(Resident(files).boot().pages, MINE, step)

    def test_failed_restore_keeps_the_saved_order(self):
        for fault in ("load", "write"):
            files = dict(self.files)
            Resident(files).boot().arrange(*MINE)
            files[DEVICE] = plist([SYS])
            ipod = Resident(files)
            if fault == "load":
                ipod.fail_load = True
            else:
                ipod.fail_write = {DEVICE}
            ipod.boot()
            self.assertEqual(sorted(i for p in ipod.pages for i in p), sorted(SYS + A))     # nothing disappears
            self.assertEqual(pages_of(files[SAVED]), MINE)
            ipod.save()
            self.assertEqual(pages_of(files[SAVED]), MINE)
            self.assertEqual(Resident(files).boot().pages, MINE)
            if fault == "load":                                 # but the user can still rearrange
                ipod.arrange(MINE[1], MINE[0], MINE[2])
                self.assertEqual(Resident(files).boot().pages, [MINE[1], MINE[0], MINE[2]])

    def test_unknown_firmware_is_left_alone(self):
        for slot in STOCK:
            ipod = Resident(dict(self.files))
            ipod.word(VTABLE + slot, 0x08200000 if slot == 0x170 else 0x08200001)
            slots = [ipod.word(VTABLE + s) for s in STOCK]
            ipod.table[0x08200000] = ipod.h_save
            if slot == 0x170:
                ipod.word(VTABLE + slot, 0x08200000)
            ipod.boot()
            self.assertEqual([ipod.word(VTABLE + s) for s in STOCK], slots)
            self.assertEqual(ipod.result, 4)
            self.assertNotIn(SAVED, ipod.files)


class LayoutsTests(Case):
    """On a resident with the restore service of NanoApps' Layouts."""

    def test_same_without_a_default(self):
        Resident(self.files, layouts=True).boot().arrange(*MINE)
        for _ in range(2):
            self.assertEqual(Resident(self.files, layouts=True).boot().pages, MINE)

    def test_layout_loaded_in_the_app_is_kept(self):
        Resident(self.files, layouts=True).boot().arrange(*MINE)
        other = [MINE[1], MINE[0], MINE[2]]
        self.files[DEVICE] = plist(other)       # written by the service, without a save
        self.assertEqual(Resident(self.files, layouts=True).boot().pages, other)

    def test_default_wins_until_an_app_is_moved(self):
        chosen = [A + ["SBMusic", "SBPhotos"], ["SBRadio", "SBFitness", "SBClocks", "SBSettings"]]
        self.files[DEFAULT] = b"S001\n"
        self.files["/Data/HomeSnapshots/S001/IconState.plist"] = plist(chosen)
        for _ in range(2):
            ipod = Resident(self.files, layouts=True).boot()
            self.assertEqual(ipod.pages, chosen)
            ipod.save()
            self.assertIn(DEFAULT, self.files)
        ipod.arrange(*MINE)
        self.assertNotIn(DEFAULT, self.files)
        self.assertIn("/Data/HomeSnapshots/S001/IconState.plist", self.files)
        self.assertEqual(Resident(self.files, layouts=True).boot().pages, MINE)

    def test_default_without_the_service_means_nothing(self):
        self.files[DEFAULT] = b"S001\n"
        Resident(self.files).boot().arrange(*MINE)
        self.assertEqual(Resident(self.files).boot().pages, MINE)


class CleanupTests(Case):
    def setUp(self):
        super().setUp()
        self.icon = lambda i: f"{SETTINGS}Icons/A-{i}.bmh"
        for i in A:
            self.files[self.icon(i)] = b"icon"
        self.files[SETTINGS + "Icons/N0dad029a.bmh"] = b"icon"

    def boot(self, times=1):
        for _ in range(times):
            before = dict(self.files)
            Resident(self.files).boot()
        return {p for p in before if p not in self.files}

    def app(self, name, folder):
        install(self.files, name)
        self.files[self.icon(name)] = b"icon"
        self.files[f"/Data/{folder}/save.txt"] = b"1"
        self.files[f"/Data/{folder}/levels/one.bin"] = b"2"

    def test_removed_app_is_cleaned_up_at_the_second_start(self):
        self.app("hb.road_rush", "RoadRush")
        self.app("hb.road", "Road")
        self.boot(2)
        uninstall(self.files, "hb.road_rush")
        self.assertEqual(self.boot(), set())
        self.assertIn(b"-hb.road_rush\n", self.files[APPS])
        self.assertEqual(self.boot(), {self.icon("hb.road_rush"), "/Data/RoadRush/save.txt", "/Data/RoadRush/levels/one.bin"})
        self.assertNotIn(b"road_rush", self.files[APPS])
        self.assertEqual(self.boot(2), set())
        self.assertIn("/Data/Road/save.txt", self.files)

    def test_reinstalled_in_between(self):
        self.app("hb.doom", "Doom")
        self.boot()
        uninstall(self.files, "hb.doom")
        self.boot()
        install(self.files, "hb.doom")
        self.assertEqual(self.boot(3), set())
        self.assertIn("/Data/Doom/save.txt", self.files)

    def test_app_that_does_not_load_keeps_its_data(self):
        self.app("hb.doom", "Doom")
        self.boot()
        manifest = "/Apps/Doom.nanoapp/manifest.napp"
        self.files[manifest] = self.files[manifest].replace(b"ok", b"BAD")
        self.assertEqual(self.boot(4), set())
        del self.files[manifest]                    # half a copy: only the folder name tells
        self.assertEqual(self.boot(4), set())

    def test_other_folder_name(self):
        self.app("hb.doom", "Doom")
        self.boot()
        uninstall(self.files, "hb.doom")
        self.files["/Apps/My Shooter.nanoapp/manifest.napp"] = b"HBNP\0hb.doom\0BAD"
        self.assertEqual(self.boot(4), set())

    def test_no_apps_folder(self):
        self.app("hb.doom", "Doom")
        self.boot()
        for p in [p for p in self.files if p.startswith("/Apps/")]:
            del self.files[p]
        ipod = Resident(self.files)
        ipod.extra = ["hb.a"]                       # from the old AllApps.pack
        ipod.boot()
        self.assertIn("/Data/Doom/save.txt", self.files)
        self.assertNotIn(b"-", self.files[APPS])

    def test_shared_and_personal_folders_stay(self):
        names = ["Notes", "Paint", "Passwords", "Contacts", "Calendar", "Reminders", "Wallet", "Books", "CountdownDays",
                 "Themer", "Settings", "Tethering", "HomeSnapshots"]
        for n in names:
            self.app("hb." + n.lower(), n)
        self.files["/Data/Converter/rates.txt"] = b"r"
        self.files["/Data/earpods.off"] = b""
        self.boot()
        kept = {p for p in self.files if p.startswith("/Data/") and "/Icons/A-" not in p}
        uninstall(self.files, *("hb." + n.lower() for n in names))
        self.assertEqual(self.boot(2), {self.icon("hb." + n.lower()) for n in names})
        self.assertLessEqual(kept, set(self.files))

    def test_leftover_icons_from_before(self):
        self.files[self.icon("hb.angrybirds")] = b"icon"
        self.files["/Data/AngryBirds/save"] = b"1"
        self.assertEqual(self.boot(), set())
        self.assertEqual(self.boot(), {self.icon("hb.angrybirds"), "/Data/AngryBirds/save"})

    def test_save_files_of_cookie_clicker(self):
        install(self.files, "hb.cookie_clicker")
        self.files["/Data/CookieNano3A.sav"] = b"1"
        self.boot(2)
        self.assertIn("/Data/CookieNano3A.sav", self.files)
        uninstall(self.files, "hb.cookie_clicker")
        self.assertEqual(self.boot(2), {"/Data/CookieNano3A.sav"})

    def test_damaged_list(self):
        self.app("hb.doom", "Doom")
        for text in (b"-", b"\n\n--\n", b"-hb.\n-hb.../..\n-hb.__\n-hb.Doom/\n", b"x" * 9000, bytes(range(256))):
            self.files[APPS] = text
            self.assertEqual(self.boot(2), set(), text[:20])



if __name__ == "__main__":
    unittest.main()

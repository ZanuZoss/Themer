"""A simulated Home Screen, disk and heap around ARM code run in Unicorn: the parts of the iPod home_order/ talks to.

The Home Screen behaves the way hardware logs show it: it reads IconState.plist before NanoApps has registered its
apps, drops the IDs it does not know, and saves the file again for every app that is added."""
import struct

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_INTR, UC_MODE_THUMB, Uc
from unicorn.arm_const import (UC_CPU_ARM_CORTEX_A8, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_SP)

DEVICE = "/iPod_Control/Device/IconState.plist"
MODEL, VTABLE, STOP, HEAP = 0x0B000000, 0x087E8904, 0x0BFF0000, 0x0B100000
STOCK = {0x90: 0x084B3027, 0xB8: 0x0849A259, 0x170: 0x08499381, 0x174: 0x084997F5}
SYSTEM = ["SBMusic", "SBPhotos", "SBRadio", "SBFitness", "SBClocks", "SBSettings"]


def plist(pages, extra=""):
    lists = "".join("<array>" + "".join(f"<string>{i}</string>" for i in page) + "</array>" for page in pages)
    return (f'<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0">\n<dict>\n\t<key>buttonBar</key>\n\t<array>\n'
            f"\t</array>\n\t<key>sbIconList</key>\n\t<array>{lists}</array>\n{extra}</dict>\n</plist>").encode()


def pages_of(data):
    text = data.decode()
    text = text[text.index("<key>sbIconList</key>"):]
    text = text[text.index("<array>") + 7:text.index("</array></array>") + 8]
    return [[i.split("</string>")[0] for i in page.split("<string>")[1:]] for page in text.split("<array>")[1:]]


class PowerLoss(Exception):
    pass


class Ipod:
    """One power cycle. `files` (path: bytes) is the disk, shared between cycles."""

    def __init__(self, files, memory=None):
        self.files = files
        uc = self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A8)
        uc.mem_map(0x08000000, 0x04000000)
        if memory:
            uc.mem_write(0x08000000, memory)
        for slot, value in STOCK.items():
            self.word(VTABLE + slot, value)
        self.word(MODEL, VTABLE)
        self.heap, self.blocks, self.open, self.strings = HEAP, {}, {}, 0
        self.known, self.pages, self.saves, self.reloads, self.log = set(SYSTEM), [], 0, 0, []
        self.hide_calls, self.show_calls = [], []
        self.fail_write = set()         # paths that cannot be written
        self.fail_load = False
        self.power = None               # power goes after so many written files
        self.view = 0
        # what the firmware does before the resident runs
        self.read_state()
        self.model_pages()
        uc.hook_add(UC_HOOK_CODE, self.firmware, None, 0x08000000, 0x0AFFFFFF)
        uc.hook_add(UC_HOOK_INTR, lambda *a: None)
        self.table = {
            0x084137A8: self.f_open, 0x08423BE0: self.f_close, 0x08417E18: self.f_ready, 0x0841CDDC: self.f_read,
            0x0841BA42: self.f_write, 0x0841B09E: self.f_truncate, 0x0840718C: lambda *a: 0,
            0x0841BB7C: lambda p, *a: self.exists(self.text(p)), 0x0840AD9C: self.f_remove, 0x083FBF22: self.f_mkdir,
            0x08049598: self.f_size, 0x083FA026: self.f_attr, 0x08157F3E: self.f_rmdir,
            0x08417B94: self.d_open, 0x08417392: self.d_next, 0x084178A8: lambda *a: 0,
            0x08423A6C: lambda o, *a: self.word(o, 0) or 0, 0x0842D96C: lambda *a: 0, 0x0842D510: lambda o, *a: self.word(o),
            0x0842B440: self.alloc, 0x0842D86C: self.free,
            0x084084B4: lambda *a: MODEL, 0x084B2FE8: lambda *a: 6, 0x08426AE8: lambda *a: 0,
            0x0842D8BC: self.s_init, 0x0842D8F4: self.s_destroy,
            0x084B3026: lambda m, s, *a: self.text(self.word(s)) in self.known,
            0x084997F4: self.h_load, 0x08499380: self.h_save, 0x0849A258: self.h_rebuild,
            0x083F4DFC: lambda *a: self.view, 0x08400596: self.h_reload,
            0x08499E68: self.hide_app, 0x0849A3DC: self.show_app,
        }

    # ---- memory
    def word(self, at, value=None):
        if value is not None:
            self.uc.mem_write(at, struct.pack("<I", value & 0xFFFFFFFF))
            return 0
        return struct.unpack("<I", self.uc.mem_read(at, 4))[0]

    def text(self, at):
        out = b""
        while b"\0" not in out:
            out += bytes(self.uc.mem_read(at + len(out), 16))
        return out.split(b"\0")[0].decode()

    def place(self, data):
        at = self.alloc(len(data))
        self.uc.mem_write(at, data)
        return at

    def alloc(self, n, *_):
        at = self.heap
        self.heap = (at + n + 63) & ~31
        assert self.heap < 0x0BE00000, 'simulated heap is full'
        self.blocks[at] = n
        self.uc.mem_write(at, b"\xa5" * n)
        return at

    def free(self, at, *_):
        del self.blocks[at]
        return 0

    def load(self, data, base):
        """A checked .hbapp image, relocated. Returns its header."""
        head = struct.unpack_from("<6I", data)
        image = bytearray(data[24:24 + head[2]].ljust(head[3], b"\0"))
        for (r,) in struct.iter_unpack("<I", data[24 + head[2]:24 + head[2] + 4 * head[4]]):
            struct.pack_into("<I", image, r, struct.unpack_from("<I", image, r)[0] + base & 0xFFFFFFFF)
        self.uc.mem_write(base, bytes(image))
        return head

    # ---- calls
    def firmware(self, uc, at, size, _):
        f = self.table.get(at)
        if not f:
            f = self.unknown(at)
        result = f(*(uc.reg_read(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)))
        if result is not None:
            uc.reg_write(UC_ARM_REG_R0, int(result))
            uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def unknown(self, at):
        raise AssertionError(f"call to {at:#x} from {self.uc.reg_read(UC_ARM_REG_LR):#x}")

    def jump(self, to, *args):
        """Continue in ARM code; it returns to whoever called the simulated function."""
        for r, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            self.uc.reg_write(r, v)
        self.uc.reg_write(UC_ARM_REG_PC, to | 1)

    def call(self, at, *args, stack=0x0BFE0000):
        self.jump(at, *args[:4])
        for i, v in enumerate(args[4:]):
            self.word(stack + 4 * i, v)
        self.uc.reg_write(UC_ARM_REG_SP, stack)
        self.uc.reg_write(UC_ARM_REG_LR, STOP | 1)
        self.error = None
        self.uc.emu_start(at | 1, STOP, count=2_000_000_000)
        assert self.uc.reg_read(UC_ARM_REG_PC) == STOP and self.uc.reg_read(UC_ARM_REG_SP) == stack
        return self.uc.reg_read(UC_ARM_REG_R0)

    # ---- disk; a folder exists through its files or an entry ending in "/"
    def find(self, path):
        return next((p for p in self.files if p.lower() == path.lower()), None)

    def is_dir(self, path):
        return any(p.lower().startswith(path.rstrip("/").lower() + "/") for p in self.files)

    def exists(self, path):
        return self.find(path) is not None or self.is_dir(path)

    def store(self, path, data):
        if self.power == 0:
            self.files[self.find(path) or path] = data[:len(data) // 2]
            raise PowerLoss
        if self.power is not None:
            self.power -= 1
        self.files[self.find(path) or path] = data

    def f_open(self, o, path, readonly, volume):
        path = self.text(path)
        ok = self.find(path) is not None if readonly else path not in self.fail_write and self.is_dir(path.rsplit("/", 1)[0])
        self.open[o] = [path, ok, 0, bytearray()]
        return 0

    def f_ready(self, o, *_):
        return self.open[o][1]

    def f_close(self, o, *_):
        del self.open[o]
        return 0

    def f_read(self, o, n, buf, got):
        path, _, at, _ = self.open[o]
        data = self.files[self.find(path)][at:at + n]
        self.uc.mem_write(buf, data)
        self.open[o][2] += len(data)
        return self.word(got, len(data))

    def f_write(self, o, n, buf, put):
        self.open[o][3] += self.uc.mem_read(buf, n)
        return self.word(put, n)

    def f_truncate(self, o, *_):
        self.store(self.open[o][0], bytes(self.open[o][3]))
        return 0

    def f_remove(self, path, *_):
        path = self.find(self.text(path))
        self.log.append(("remove", path))
        return self.files.pop(path, None) is None

    def f_mkdir(self, path, *_):
        path = self.text(path)
        if self.is_dir(path):
            return 13
        self.files[path + "/"] = b""
        return 0

    def f_size(self, path, out, *_):
        path = self.find(self.text(path))
        if path is None:
            return 1
        self.uc.mem_write(out, struct.pack("<Q", len(self.files[path])))
        return 0

    def f_attr(self, path, out, *_):
        path = self.text(path)
        if not self.exists(path):
            return 1
        self.uc.mem_write(out, bytes([0x10 | 1 if self.is_dir(path) else 0x20]))
        return 0

    def f_rmdir(self, path, *_):
        path = self.text(path).rstrip("/")
        self.log.append(("rmdir", path))
        self.files.pop(path + "/", None)
        return self.is_dir(path)

    def d_open(self, o, path, *_):
        path = self.text(path).rstrip("/").lower() + "/"
        names = {}
        for p in self.files:
            if p.lower().startswith(path) and len(p) > len(path):
                name, _, rest = p[len(path):].partition("/")
                names[name] = names.get(name, False) or bool(_)
        self.open[o] = list(names.items())
        return 0

    def d_next(self, o, out, is_dir, *_):
        if not self.open[o]:
            return 0
        name, folder = self.open[o].pop(0)
        self.word(out, self.scratch(name.encode()))
        self.uc.mem_write(is_dir, bytes([folder]))
        return 1

    def scratch(self, data):
        self.at = getattr(self, "at", 0) % 64 + 1
        self.uc.mem_write(0x0BE00000 + self.at * 512, data + b"\0")
        return 0x0BE00000 + self.at * 512

    # ---- strings and the Home Screen
    def s_init(self, o, text, *_):
        self.strings += 1
        self.word(o, self.scratch(self.text(text).encode()))
        return o

    def s_destroy(self, *_):
        self.strings -= 1
        return 0

    def model_pages(self):
        self.uc.mem_write(MODEL + 0x88, struct.pack("<3I", 0x0B010000, 0x0B010000 + 12 * len(self.pages), 0x0B018000))

    def read_state(self):
        self.pages = [page for page in ([i for i in page if i in self.known] for page in pages_of(self.files[DEVICE])) if page]

    def h_load(self, *_):
        if self.fail_load:
            self.fail_load = False
            return 0
        assert self.word(MODEL + 0x88) == self.word(MODEL + 0x8C), "loaded on top of the old pages"
        self.read_state()
        self.model_pages()
        return 1

    def h_save(self, *_):
        self.saves += 1
        self.store(DEVICE, plist([p for p in self.pages if p], "\t<key>sbIconHistoryList</key>\n\t<array>\n\t</array>\n"))
        return 1

    def h_rebuild(self, model, pages, *_):
        assert (model, pages) == (MODEL, MODEL + 0x88)
        self.rebuilt = True
        return 0

    def h_reload(self, *_):
        self.reloads += 1
        return 0

    def hide_app(self, model, data, *_):
        assert model == MODEL
        name = self.text(data + 2)
        self.hide_calls.append(name)
        self.pages = [[n for n in page if n != name] for page in self.pages]
        self.pages = [page for page in self.pages if page]
        self.model_pages()
        return 0

    def show_app(self, model, data, *_):
        assert model == MODEL
        name = self.text(data + 2)
        self.show_calls.append(name)
        self.add(name)
        return 0

    def add(self, name):
        """What the Home Screen does with a new item: the first page with room, else a new page. Saved by the caller."""
        self.known.add(name)
        if any(name in p for p in self.pages):
            return
        page = next((p for p in self.pages if len(p) < 6), None)
        if page is None:
            page = []
            self.pages.append(page)
        page.append(name)
        self.model_pages()

    def save(self):
        """The Home Screen saving on its own, after an edit for example."""
        return self.call(self.word(VTABLE + 0x170) & ~1, MODEL)

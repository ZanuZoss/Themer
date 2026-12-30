"""Themer's own .hbapp running in Unicorn with a simulated disk, OS heap, bitmap cache and finger.

The resident's side of the contract is copied from NanoApps: the image and its zeroed memory are one heap block,
aux_block is freed after the app has quit, and nothing else is."""
import base64
import hashlib
import struct
import subprocess
import zlib

from fake_ipod import DEVICE, Ipod, plist
from unicorn import UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_LR

W, H = 240, 432
FB, SHARED, SYS = 0x0BE80000, 0x0BF00000, 0x0BF10000
CACHE, TABLE, FIRST, COUNT = 0x089A78D0, 0x08A00000, 0x0DAD0151, 0x240
ICON, CLOCK, TOUCH = 32 + 112 * 112 * 4, 0x3C700484, 0x089A5298
STACK, STACK_SIZE = 0x0BFE0000, 0x20000


def png(w, h, pixel, kind=6, interlace=False, idat=0, palette=b"", trns=b""):
    """pixel(x, y) -> bytes of one 8-bit pixel (kind 0, 2, 3, 4 or 6)."""
    passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]
    raw = bytearray()
    for x0, y0, dx, dy in passes if interlace else [(0, 0, 1, 1)]:
        before = None
        for y in range(y0, h, dy):
            row = b"".join(pixel(x, y) for x in range(x0, w, dx))
            if not row:
                continue
            if before is None:
                raw += b"\0" + row
            else:           # "up" filter
                raw += b"\2" + bytes((a - b) & 255 for a, b in zip(row, before))
            before = row
    data = zlib.compress(bytes(raw), 6)
    cut = idat or len(data)

    def chunk(name, body):
        return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, kind, 0, 0, interlace)) +
            (chunk(b"PLTE", palette) if palette else b"") + (chunk(b"tRNS", trns) if trns else b"") +
            b"".join(chunk(b"IDAT", data[i:i + cut]) for i in range(0, len(data), cut)) + chunk(b"IEND", b""))


def bmp(w, h, pixel, bits=24, top_down=False):
    """pixel(x, y) -> (r, g, b)."""
    rows = []
    for y in range(h) if top_down else reversed(range(h)):
        row = b"".join(bytes(reversed(pixel(x, y))) + (b"\xff" if bits == 32 else b"") for x in range(w))
        rows.append(row + bytes(-len(row) % 4))
    body = b"".join(rows)
    return (b"BM" + struct.pack("<IHHI", 54 + len(body), 0, 0, 54) +
            struct.pack("<IiiHHIIiiII", 40, w, -h if top_down else h, 1, bits, 0, len(body), 0, 0, 0, 0) + body)


# A 120x216 JPEG stored on its side and marked "turn a quarter clockwise": red on top, blue below
TURNED_JPEG = base64.b64decode(
    "/9j/4AAQSkZJRgABAQAAAQABAAD/4QAiRXhpZgAATU0AKgAAAAgAAQESAAMAAAABAAYAAAAAAAD/2wBDAAYEBQYFBAYGBQYHBwYI"
    "ChAKCgkJChQODwwQFxQYGBcUFhYaHSUfGhsjHBYWICwgIyYnKSopGR8tMC0oMCUoKSj/2wBDAQcHBwoIChMKChMoGhYaKCgoKCgo"
    "KCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCgoKCj/wAARCAB4ANgDASIAAhEBAxEB/8QAHwAAAQUBAQEB"
    "AQEAAAAAAAAAAAECAwQFBgcICQoL/8QAtRAAAgEDAwIEAwUFBAQAAAF9AQIDAAQRBRIhMUEGE1FhByJxFDKBkaEII0KxwRVS0fAk"
    "M2JyggkKFhcYGRolJicoKSo0NTY3ODk6Q0RFRkdISUpTVFVWV1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKj"
    "pKWmp6ipqrKztLW2t7i5usLDxMXGx8jJytLT1NXW19jZ2uHi4+Tl5ufo6erx8vP09fb3+Pn6/8QAHwEAAwEBAQEBAQEBAQAAAAAA"
    "AAECAwQFBgcICQoL/8QAtREAAgECBAQDBAcFBAQAAQJ3AAECAxEEBSExBhJBUQdhcRMiMoEIFEKRobHBCSMzUvAVYnLRChYkNOEl"
    "8RcYGRomJygpKjU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6goOEhYaHiImKkpOUlZaXmJmaoqOkpaanqKmq"
    "srO0tba3uLm6wsPExcbHyMnK0tPU1dbX2Nna4uPk5ebn6Onq8vP09fb3+Pn6/9oADAMBAAIRAxEAPwDziiiivjz+jwooooAKKKKA"
    "CiiigAooooAKKKKACuBrvq4Gv1/wp/5i/wDuH/7eflniX/zC/wDb/wD7YFFFFfsB+WBRRRQAUUUUAFFFFABRRRQAUUUUAFFFFAHf"
    "UUUV/IB/UwUUUUAFFFFABRRRQAUUUUAFFFFABXA131cDX6/4U/8AMX/3D/8Abz8s8S/+YX/t/wD9sCiiiv2A/LAooooAKKKKACii"
    "igAooooAKKKKACiiigDvqKKK/kA/qYKKKKACiiigAooooAKKKKACiiigArga76uBr9f8Kf8AmL/7h/8At5+WeJf/ADC/9v8A/tgU"
    "UUV+wH5YFFFFABRRRQAUUUUAFFFFABRRRQAUUUUAd9RRRX8gH9TBRRRQAUUUUAFFFFABRRRQAUUUUAFcDXfVwNfr/hT/AMxf/cP/"
    "ANvPyzxL/wCYX/t//wBsCiiiv2A/LAooooAKKKKACiiigAooooAKKKKACiiigDvqKKK/kA/qYKKKKACiiigAooooAKKKKACiiigA"
    "rga76uBr9f8ACn/mL/7h/wDt5+WeJf8AzC/9v/8AtgUUUV+wH5YFFFFABRRRQAUUUUAFFFFABRRRQAUUUUAd9RRRX8gH9TBRRRQA"
    "UUUUAFFFFABRRRQAUUUUAFcDXfVwNfr/AIU/8xf/AHD/APbz8s8S/wDmF/7f/wDbAooor9gPywKKKKACiiigAooooAKKKKACiiig"
    "AooooA76iiiv5AP6mCiiigAooooAKKKKACiiigAooooAK4Gu+rga/X/Cn/mL/wC4f/t5+WeJf/ML/wBv/wDtgUUUV+wH5YFFFFAB"
    "RRRQAUUUUAFFFFABRRRQAUUUUAd9RRRX8gH9TBRRRQAUUUUAFFFFABRRRQAUUUUAFcDRRX6/4U/8xf8A3D/9vPyzxL/5hf8At/8A"
    "9sCiiiv2A/LAooooAKKKKACiiigAooooAKKKKACiiigD/9k=")


def icon_file(seed):
    return (struct.pack("<HHHH", 0x1888, 1, 112, 448) + bytes(8) + struct.pack("<IIII", 112, 112, 0, ICON - 32) +
            b"".join(bytes(((x * 2 + seed) & 255, (y * 2) & 255, seed * 40 & 255, 255 if 8 < x < 104 else 90))
                     for y in range(112) for x in range(112)))


def manifest(sbid, name):
    strings = sbid.encode() + b"\0" + name.encode() + b"\0"
    bundle = bytearray(52)
    size = 52 + len(strings)
    struct.pack_into("<I", bundle, 0, 0x50414248)
    struct.pack_into("<3I", bundle, 36, 52, 52 + len(sbid) + 1, size)
    return struct.pack("<9I", 0x504E4248, 1, 0, 0, 0, size, 0, 0, 0) + bundle + strings


def symbols(elf):
    out = subprocess.run(["arm-none-eabi-nm", "-S", str(elf)], capture_output=True, text=True, check=True).stdout
    return {p[-1]: (int(p[0], 16), int(p[1], 16) if len(p) == 4 else 0) for p in map(str.split, out.splitlines())}


class Heap:
    """First fit, joined on free: what matters is the peak and the largest block."""

    def __init__(self, base, size):
        self.base, self.size, self.used, self.peak, self.biggest = base, size, {}, 0, 0

    def gaps(self):
        at = self.base
        for a in sorted(self.used):
            if a > at:
                yield at, a - at
            at = a + self.used[a][0]
        if at < self.base + self.size:
            yield at, self.base + self.size - at

    def total(self):
        return sum(n for n, _ in self.used.values())

    def alloc(self, n, who):
        need = (n + 32 + 31) & ~31
        at = next((a for a, room in self.gaps() if room >= need), 0)
        if at:
            self.used[at] = (need, who)
            self.peak, self.biggest = max(self.peak, self.total()), max(self.biggest, n)
        return at


class ThemerApp(Ipod):
    def __init__(self, app, files, heap=0xD00000, elf=None, memory=None, color=2):
        self.free_heap, self.failures, self.refuse = Heap(0x0B100000, heap), [], None
        super().__init__(files, memory)
        self.color, self.down, self.clock, self.names = color, (0, 0, 0), 1_000_000, symbols(elf) if elf else {}
        self.uc.mem_map(CLOCK & ~0xFFF, 0x1000)
        for i in range(8):                      # empty touch queues
            head = TOUCH + i * 0x18
            end = SYS + 0x1000 + i * 16
            self.word(end, end), self.word(end + 4, end)
            self.word(head + 16, end), self.word(head + 20, 0)
        if not memory:
            self.uc.mem_write(CACHE, struct.pack("<3I", FIRST, COUNT, TABLE))
            for i in range(COUNT):
                size = ICON if 0x0DAD0299 <= FIRST + i <= 0x0DAD02A3 else 0 if i >= COUNT - 64 else 5000 + i
                self.uc.mem_write(TABLE + 24 * i, struct.pack("<4I", 0, 0x1000 * (i + 1) if size else 0, size, 0))
        self.table.update({
            0x08417824: lambda *a: self.free_heap.size - self.free_heap.total(),
            0x0800CBB8: lambda *a: max((n for _, n in self.free_heap.gaps()), default=0),
            0x08423800: lambda *a: SYS, 0x0845AF64: self.set_color, 0x0842AE80: lambda *a: 0,
        })
        self.word(SYS + 0x74, color)
        self.app = app
        self.launch()

    def set_color(self, inst, color, *_):
        return self.word(SYS + 0x74, color)

    # ---- the resident's part
    def launch(self):
        head = struct.unpack_from("<6I", self.app)
        self.span = head[3]
        self.image = self.free_heap.alloc(self.span, "image") + 32
        assert self.image > 32, "the app does not fit"
        self.uc.mem_write(self.image, b"\xa5" * self.span)
        self.load(self.app, self.image)
        self.uc.mem_write(SHARED, bytes(0x200))
        self.uc.mem_write(SHARED, struct.pack("<2I4i", 0x48534248, 2, 0, 0, 0, 0))
        self.uc.mem_write(STACK - STACK_SIZE, b"\x5a" * STACK_SIZE)
        self.uc.mem_write(FB, bytes(W * H * 4))
        self.free_heap.peak = self.free_heap.biggest = 0
        self.tick()
        self.frame = self.call(self.image + head[1], 0, FB, W, H, SHARED, stack=STACK - 64)
        assert self.frame, "the app refused to start"

    @property
    def aux(self):
        return self.word(SHARED + 24)

    def quit(self):
        """Leaves Themer. Returns the blocks nobody can free any more, except pinned cache rows."""
        if self.aux:
            self.free(self.aux)
        self.free(self.image)
        pinned = {self.word(TABLE + 24 * i) for i in range(COUNT)}
        return {a: v for a, v in self.free_heap.used.items() if a + 32 not in pinned}

    def alloc(self, n, *_):
        if not hasattr(self, "down"):
            return super().alloc(n)
        if self.refuse is not None and self.refuse(n):
            self.failures.append(n)
            return 0
        at = self.free_heap.alloc(n, self.uc.reg_read(UC_ARM_REG_LR))
        if not at:
            self.failures.append(n)
            return 0
        self.uc.mem_write(at + 32, b"\xa5" * n)
        return at + 32

    def free(self, at, *_):
        size, _ = self.free_heap.used.pop(at - 32)
        self.uc.mem_write(at - 32, b"\xdd" * size)      # use after free shows up in the pictures
        return 0

    # ---- frames and touch
    def tick(self, ms=16):
        self.clock += ms * 1000
        self.word(CLOCK, self.clock)

    def frames(self, n=1):
        for _ in range(n):
            self.tick()
            self.uc.mem_write(SHARED + 8, struct.pack("<4i", 0x54504E54, *self.down))
            self.call(self.frame & ~1, stack=STACK - 64)

    def tap(self, x, y, settle=16):
        self.touch(x, y)
        self.frames(3)
        self.release()
        self.frames(settle)

    def touch(self, x, y):
        self.down = (x, y, 1)

    def release(self):
        self.down = (*self.down[:2], 0)

    def drag(self, x0, y0, x1, y1, steps=8, settle=40):
        for i in range(steps + 1):
            self.touch(x0 + (x1 - x0) * i // steps, y0 + (y1 - y0) * i // steps)
            self.frames()
        self.release()
        self.frames(settle)

    def fingers(self, *points):
        """Real fingers in the OS queues (the wallpaper preview reads them)."""
        for i in range(8):
            head, end, node = TOUCH + i * 0x18, SYS + 0x1000 + i * 16, SYS + 0x2000 + i * 32
            if i < len(points):
                self.uc.mem_write(node, struct.pack("<6I", end, end, i, 0, *points[i]))
                self.word(end, node), self.word(end + 4, node), self.word(head + 20, 1)
            else:
                self.word(end, end), self.word(end + 4, end), self.word(head + 20, 0)
        self.frames()

    # ---- results
    def screen(self):
        return bytes(self.uc.mem_read(FB, W * H * 4))

    def look(self):
        return hashlib.sha256(self.screen()).hexdigest()[:12]

    def save(self, path):
        data = self.screen()
        rgb = bytearray(W * H * 3)
        rgb[0::3], rgb[1::3], rgb[2::3] = data[2::4], data[1::4], data[0::4]
        raw = b"".join(b"\0" + rgb[y * W * 3:(y + 1) * W * 3] for y in range(H))
        body = lambda n, b: struct.pack(">I", len(b)) + n + b + struct.pack(">I", zlib.crc32(n + b))
        open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + body(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) +
                               body(b"IDAT", zlib.compress(raw, 1)) + body(b"IEND", b""))

    def heap_now(self):
        return self.free_heap.total()

    def stack_used(self):
        data = bytes(self.uc.mem_read(STACK - STACK_SIZE, STACK_SIZE))
        return STACK_SIZE - next(i for i, b in enumerate(data) if b != 0x5A)

    def pool(self):
        """(bytes in use, largest free block, pool size) of LVGL's own heap, from its block list."""
        at, size = self.names["work_mem_int.0"]
        data = bytes(self.uc.mem_read(self.image + at, size))
        # the pool follows the control block; its first header is the first word whose chain ends exactly at the end
        control = struct.unpack_from("<I", data, 0)
        for start in range(0x100, 0x2000, 4):
            pos, used, free = start, 0, 0
            while pos + 8 <= size:
                word, = struct.unpack_from("<I", data, pos + 4)
                n = word & ~3
                if n == 0:
                    break
                if word & 1:
                    free = max(free, n)
                else:
                    used += n + 4
                pos += n + 4
            if pos == size - 8 and used:
                return used, free, size
        raise AssertionError("no block list")


def disk():
    """A small, made-up iPod disk with every kind of picture Themer opens."""
    apps = ["Alpha", "Bravo", "Charlie", "Delta", "Echo", "Foxtrot", "Golf"]
    order = [["SBMusic", "SBVideos", "SBPhotos", "SBRadio", "SBClocks", "SBSettings"],
             ["SBPodcasts", "SBFitness", "SBAudiobooks", "SBITunesU", "SBVoiceMemos"] + ["hb.alpha"],
             ["hb." + a.lower() for a in apps[1:]]]
    files = {DEVICE: plist(order), "/iPod_Control/Device/iPodSettings.xml": b"<x><Wallpaper>1</Wallpaper></x>"}
    for i, app in enumerate(apps):
        files[f"/Apps/{app}.nanoapp/manifest.napp"] = manifest("hb." + app.lower(), app)
        files[f"/Apps/{app}.nanoapp/icon.bin"] = icon_file(i)
    files["/Apps/Themer.nanoapp/icon.bin"] = icon_file(9)
    walls = "/Data/Themer/Wallpapers/"
    rainbow = lambda w, h: lambda x, y: (x * 255 // w, y * 255 // h, (x * y >> 4) & 255)
    files[walls + "A screen.bmp"] = bmp(240, 432, rainbow(240, 432))
    files[walls + "B wide top down.bmp"] = bmp(500, 300, rainbow(500, 300), 32, True)
    files[walls + "C photo.png"] = png(360, 640, lambda x, y: bytes(rainbow(360, 640)(x, y)), 2, idat=700)
    files[walls + "D clear.png"] = png(300, 300, lambda x, y: bytes((255, x & 255, y & 255, (x + y) & 255)), 6)
    files[walls + "E laced.png"] = png(200, 380, lambda x, y: bytes((x, 255 - x, y & 255, 255)), 6, True)
    files[walls + "F palette.png"] = png(1000, 260, lambda x, y: bytes(((x // 9 + y // 7) & 63,)), 3,
                                         palette=bytes(i * k & 255 for i in range(64) for k in (4, 7, 11)))
    files[walls + "G tall grey.png"] = png(120, 700, lambda x, y: bytes(((x + y) & 255,)), 0)
    files[walls + "H not a picture.png"] = b"\x89PNG\r\n\x1a\n" + bytes(200)
    files[walls + "I other.jpg"] = bytes(500)
    files[walls + "More/J small.bmp"] = bmp(100, 100, rainbow(100, 100))
    for i in range(40):
        files[walls + f"Many/pic {i:02}.bmp"] = bmp(60, 108, lambda x, y: (i * 6, x * 4, y * 2))
    icons = "/Data/Themer/Icons/"
    disc = lambda n, s: lambda x, y: bytes((x * 255 // n, s, y * 255 // n, 255 if (2 * x - n) ** 2 + (2 * y - n) ** 2 < n * n else 0))
    for i, name in enumerate(["Music", "Photos", "alpha", "Bravo", "Foxtrot"]):
        files[icons + f"Pack/{name}.png"] = png(180, 180, disc(180, i * 50), 6, idat=900 if i == 1 else 0)
    files[icons + "Pack/Clock.png"] = png(90, 60, lambda x, y: bytes((x * 2, y * 4, 9)), 2)
    files[icons + "Music.png"] = png(64, 64, disc(64, 99), 6)
    for i in range(30):
        files[icons + f"Lots/icon {i:02}.png"] = png(40, 40, disc(40, i * 8), 6)
    return files

#!/usr/bin/env python3
"""Embed the supplied iPod icon and wallpaper previews into Themer's app."""
from __future__ import annotations

import argparse
from io import BytesIO
from pathlib import Path

from PIL import Image


def c_array(name: str, data: bytes) -> str:
    lines = [f"static const uint8_t {name}[] = {{"]
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{x:02x}" for x in data[i:i + 16]) + ",")
    lines.append("};")
    return "\n".join(lines)


def png_bytes(path: Path, size: tuple[int, int] | None = None) -> bytes:
    image = Image.open(path).convert("RGBA")
    if size:
        image = image.resize(size, Image.Resampling.LANCZOS)
    out = BytesIO()
    image.save(out, format="PNG", optimize=True)
    return out.getvalue()


def icon_rgb565a(path: Path) -> bytes:
    image = Image.open(path).convert("RGBA")
    # Keep the entire source canvas. The thumbnail is a 100x100 scale of the
    # original icon, with no crop or mask.
    image = image.resize((100, 100), Image.Resampling.LANCZOS)
    packed = bytearray()
    for r, g, b, a in image.getdata():
        value = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        packed.extend((value & 0xff, value >> 8, a))
    return bytes(packed)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--icons", type=Path, required=True)
    parser.add_argument("--wallpapers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    icons = []
    for path in sorted(args.icons.glob("*_1888.png")):
        resource_id = int(path.name.split("_", 1)[0])
        if Image.open(path).size != (112, 112):
            raise SystemExit(f"native icon must be 112x112: {path}")
        data = icon_rgb565a(path)
        icons.append((resource_id, data))

    wallpapers = []
    for path in sorted(args.wallpapers.glob("*.png")):
        if "_" not in path.stem:
            continue
        resource_id = int(path.name.split("_", 1)[0])
        image = Image.open(path)
        if image.size != (117, 200):
            continue  # use the duplicate preview artwork to keep the app compact
        # The 48 style variants use preview IDs 13 above their full-size rows;
        # the two neutral wallpapers are only 3 IDs apart in the resource DB.
        wallpaper_id = resource_id - (3 if resource_id >= 229442322 else 13)
        # A 128-color indexed preview keeps the icon screen artwork compact
        # enough for the nano's small app heap while preserving its gradients.
        preview = Image.open(path).convert("RGB").resize((60, 108), Image.Resampling.LANCZOS)
        preview = preview.quantize(colors=128, method=Image.Quantize.MEDIANCUT,
                                   dither=Image.Dither.FLOYDSTEINBERG)
        encoded = BytesIO()
        preview.save(encoded, format="PNG", optimize=True)
        wallpapers.append((wallpaper_id, encoded.getvalue()))
    if len(icons) != 11 or len(wallpapers) != 50:
        raise SystemExit(f"expected 11 app icons and 50 full-size wallpapers; found {len(icons)} and {len(wallpapers)}")

    parts = [
        "/* Generated from the provided Desktop iPodsApps and allipodswallpapers. */",
        '#include "themer_assets.h"',
        "",
    ]
    for i, (_, data) in enumerate(icons):
        parts.append(c_array(f"s_native_icon_{i}", data))
    parts.append("")
    for i, (_, data) in enumerate(wallpapers):
        parts.append(c_array(f"s_default_wallpaper_{i}", data))
    parts += ["", "const themer_icon_asset_t themer_native_icons[] = {"]
    for i, (resource_id, data) in enumerate(icons):
        parts.append(f"    {{0x{resource_id:08x}u, s_native_icon_{i}, {len(data)}u}},")
    parts += ["};", f"const uint32_t themer_native_icon_count = {len(icons)}u;", "",
              "const themer_png_asset_t themer_default_wallpapers[] = {"]
    for i, (resource_id, data) in enumerate(wallpapers):
        parts.append(f"    {{0x{resource_id:08x}u, s_default_wallpaper_{i}, {len(data)}u}},")
    parts += ["};", f"const uint32_t themer_default_wallpaper_count = {len(wallpapers)}u;", ""]
    args.output.write_text("\n".join(parts))
    print(f"wrote {args.output} ({args.output.stat().st_size} bytes)")


if __name__ == "__main__":
    main()

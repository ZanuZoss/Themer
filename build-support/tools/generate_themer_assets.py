#!/usr/bin/env python3
"""Make the stock icon and wallpaper previews Themer reads from its app folder (themer/bundle/Previews)."""
from __future__ import annotations

import argparse
from io import BytesIO
from pathlib import Path

from PIL import Image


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

    args.output.mkdir(parents=True, exist_ok=True)
    for resource_id, data in icons:
        (args.output / f"icon-{resource_id:08x}.565a").write_bytes(data)
    for resource_id, data in wallpapers:
        (args.output / f"wallpaper-{resource_id:08x}.png").write_bytes(data)
    print(f"wrote {len(icons) + len(wallpapers)} files to {args.output}")


if __name__ == "__main__":
    main()

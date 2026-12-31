# Themer V6

V6 starts from V5 Source Clean. It contains the memory work and Home Screen
order add-on from Themer PR #2 and the JPEG decoder from PR #3, but not PR #2's
automatic `/Data` cleanup.

## Memory

- Wallpaper and icon pictures live in a block owned by the visible screen
  instead of permanent arrays in the app image.
- PNG data is decoded and resized row by row. BMP is read in pieces.
- The stock previews are files in `themer/bundle/Previews` (61 files) instead
  of a generated C array.
- LVGL is built with the subset Themer uses and its pool is 128 KB.
- Fixed an empty-folder thumbnail leak, silent BMP read errors and a lost
  icon-size limit.

## JPEG

- Wallpapers and icons may be 8-bit baseline or progressive JPEG: 4:4:4,
  4:2:2, 4:2:0, grayscale, RGB, restart markers and EXIF orientation 1–8.
- Wallpaper JPEG uses the existing crop, zoom and preview flow. Icon JPEG is
  fitted into 112×112 (or the picker's 32×32 thumbnail) with transparent
  padding and can be chosen individually or from an icon pack folder.
- Compared with PR #3: JPEG is accepted with more than 256 KB of metadata
  before the frame header, EXIF after the frame header is read, truncated
  JPEG is rejected, and a >8192 px JPEG is reported as too large.

The whole compressed file is read into one heap block. Large or rotated
photos can still need several MB of free memory.

## Home Screen arrangement

V6 also contains PR #2's Home Screen order add-on, without its deleted-app
cleanup module. The patcher appends a second extension to the resident and
chains it through Themer's existing registration slot:

    resident registration -> Themer -> home order -> original registration

The add-on holds back the saves made while NanoApps registers apps, restores
the saved order, then follows later legitimate saves. It is a separate
function and does not delete app data. Opening the new build once is enough
to patch the resident; a restart activates it.

## Credits and icon-picker fixes

- Added a Credits section to the main menu. It reads
  `themer/bundle/credits.txt`, so contributors can add themselves without a
  code change. The original owner logo stays on the main menu.
- Fixed the icon picker's 32×32 thumbnails: they read the icon buffer as R,G,B
  although it is B,G,R,A, which swapped red and blue. The icon grid itself was
  already correct.
- The picker now caches every thumbnail (up to 64) instead of re-decoding seven
  images for every scrolled row. Moving one row decodes only newly exposed
  images.
- The Credits card scrolls when the contributor list is long, and its header
  title is centred.
- A fifth main-menu item, **Hide Apps**, toggles installed apps through the
  NanoApps Home Screen API. It stores its state in `hidden_apps.txt`; the
  home-order extension filters that IDs at boot. There is also **Show All
  Hidden Apps**. Themer itself cannot be hidden. The list is built from all
  installed apps, so a hidden app remains listed when Themer is opened again.
  Rows use green/grey iOS-style switches instead of "Shown"/"Hidden" text.
  A row with a long name grows to two text lines and pushes following rows
  down; row padding no longer makes the title collide with the switch.
  In the main menu **Hide Apps** now comes immediately before **Credits**.
- Icon pages slide in as a whole 240 px-wide sheet over 180 ms, including when
  a page dot is tapped. A second thumbnail buffer pre-renders the next page
  while idle, so the following swipe does not synchronously read the six icon
  files. Icon thumbnails are now 86 px and names wrap to a second line.
- The Themer Home icon is the purple palette artwork in
  `themer/Assets/Themer.png`; `themer/icon.bin` carries the same 112×112
  transparent image in the native BGRA format.
- The **Hide Apps** title is centred on the screen independently of the back
  arrow.
- The public release ZIP has only `Apps/Themer.nanoapp`, the nine example
  icons and the two sample wallpapers `Themer.png` and `Themer.bmp`. It has
  no personal `Settings` data.

## Measured

Same compiler/toolchain, macOS build:

| Build | Loader `span` |
|---|---:|
| V5 Source Clean | 3,887,604 bytes |
| V6 | 431,496 bytes |

That is 89.3% less than V5. This is the one block the app loader must find to
open Themer. It is not the peak working memory while an image is decoded.

## Checks

- The full emulator suite (`test_app.py`) passes, including PNG/BMP decoding,
  icon packs, turned JPEG and allocation failures.
- V6 memory regressions pass: empty-folder block release, relaunch heap
  stability, and PNG/BMP screens byte-identical to the pre-JPEG V6.
- JPEG checks pass for large metadata, truncated input and JPEG icon
  application. Both individual icon selection and icon-pack batching are
  covered.
- Home Screen order tests pass: restarts, page boundaries, Layouts, unknown
  firmware, power loss at each write. Patcher tests pass, including the real
  resident backup from the iPod (124,708 → 150,504 bytes).
- Credits navigation and the corrected JPEG icon-picker thumbnail colour are
  covered by regression tests.
- The long Credits list scroll, icon-page swipe and hide/show controls are
  covered by emulator tests.
- Progressive and baseline JPEG decoded to the same pixels at every tested
  size (1/8, 1/4, 1/2, full).
- The generated package contains the 61 preview files.

## Hardware

The memory-only V6 and JPEG wallpaper build were accepted on the nano.
The final consolidated V6 (JPEG wallpapers and icons, still showing
Version 6) needs that same short device check.

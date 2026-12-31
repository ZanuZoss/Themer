# Changing the nanoOS system font — feasibility

Short answer: **possible in principle, but not as a normal Themer feature in
its current form.** Replacing a font is already proven by another project, but
it is done by modifying and re-flashing firmware, not by an app writing a file
on the iPod.

## What is already known

The nanoOS system fonts are TrueType files in the firmware's FAT resource
image, under `/Resources/Fonts/` (for example `Helvetica.ttf` and
`HelveticaBold.ttf`). The [ipod_theme project](https://github.com/unknown321/ipod_theme)
replaces those TTF files inside `rsrc.bin`, copies the original font's name
table into the replacement, repacks `Firmware.MSE` in an IPSW, swaps the OS
images, and installs that custom firmware. Its
[font patch](https://github.com/unknown321/ipod_theme/blob/master/helpers/fat_patch.py)
is concrete proof that the OS accepts modified TrueType fonts.

That route needs an IPSW/firmware install and has recovery risk. It is not the
same as Themer's resident patches: Themer runs inside nanoOS and can rewrite
the user volume through its file API, but `/Resources/Fonts` is inside the
firmware resource image, not on that volume. It cannot simply write a new font
there from the app.

## What a Themer implementation would require

There are two distinct designs:

1. **Offline firmware font pack** — use the ipod_theme method to replace the
   TTFs in a custom IPSW. This is the known-working route, but it is a
   firmware installer, not an on-device Themer setting. It also contradicts
   Themer's "no IPSW restoring" promise and needs a tested recovery path.
2. **Runtime hook** — intercept the nanoOS font loader or the font record it
   fills, so the stock renderer receives the bytes/metrics of a different TTF.
   nanoOS already parses TTF (the files in the firmware prove that), so a
   full rasterizer would not necessarily be needed. But nobody in the code
   available here has published the font-loader address, object layout, cache
   behaviour or a way to add/replace a font without touching `rsrc`. This
   would need firmware reverse engineering, and a wrong hook could break all
   text or boot.

## Limits even after a font hook

- A "system font" does not automatically cover text drawn by NanoApps —
  those apps use their own LVGL fonts, so they would keep their current
  typefaces unless each app also supports the new font.
- Different font faces (regular, bold, small/large sizes), missing glyphs,
  fallback and non-Latin characters must be checked. ipod_theme itself warns
  that not every TTF is compatible and that a bad font can prevent boot.
- The implementation must stay reversible and must not replace the firmware
  fonts in place without a recovery method.

## Recommendation

Do not add this to V6 yet. The safe next step would be a separate research
project: use ipod_theme as the reference for the resource format, inspect how
nanoOS reads `/Resources/Fonts` at boot, and first prove a reversible font
swap on a test unit. A reliable fallback to the stock font and separate
flashing/recovery instructions are prerequisites.

Sources:

- [unknown321/ipod_theme](https://github.com/unknown321/ipod_theme)
- [ipod_theme font patch](https://github.com/unknown321/ipod_theme/blob/master/helpers/fat_patch.py)
- [ipod_theme firmware repack](https://github.com/unknown321/ipod_theme/blob/master/src/main.rs)

<h1 align="center">
  <img src="Assets/Themer.png" width="72" alt="Themer" valign="middle">
  &nbsp; Themer
</h1>

<p align="center">
  <img src="Assets/blackipod.png" height="500">
  &nbsp;&nbsp;&nbsp;
  <img src="Assets/silveripod.png" height="500">
</p>

<p align="center">
  <a href="https://github.com/ZanuZoss/Themer?tab=License-1-ov-file"><img src="https://img.shields.io/badge/License-Themer%20Attribution-blue?style=flat-square" alt="License"></a>
  <a href="https://github.com/ZanuZoss/Themer/blob/main/contributors.md"><img src="https://img.shields.io/github/contributors/ZanuZoss/Themer?style=flat-square" alt="Contributors"></a>
  <a href="https://github.com/nfzerox/NanoApps"><img src="https://img.shields.io/badge/Built%20with-NanoApps-4B8BFF?style=flat-square" alt="Built with NanoApps"></a>
</p>


Themer allows for customising assets of iPod nano operating system in a really easy way, without IPSW Restoring.

Themer can change wallpapers and app icons. It supports `.png` and `.bmp` images, and you can resize or zoom an image to set it up as wallpaper. You can also change system colors.

Everything stays even after restarting the iPod.

## Features

- Change the Home Screen wallpaper.
- Replace app icons.
- Create and use custom icon packs.
- Change system colors.
- Adjust wallpaper crop with pinch and drag.
- Changes persist after restarting the iPod.
- Keeps your Home Screen arrangement after restarting the iPod.
- Removes what deleted apps leave behind in `/Data`.
- No IPSW restoring required.

## Download and install

<p align="center">
  <a href="https://napps.store/app/themer-7fc4fc">
    <img
      src="https://img.shields.io/badge/DOWNLOAD-napps.store-4B8BFF?style=for-the-badge&logoColor=white"
      alt="Download from napps.store"
      width="320"
    >
  </a>
</p>

This is version 5.1.

### To install Themer manually:

1. Connect the iPod to your computer and open it in **Finder** (Mac) or **File Explorer** (Windows).
2. Open the iPod's `Apps` folder. If it is missing, [NanoApps](https://github.com/nfzerox/NanoApps#download-and-install-nanoapps) is not installed correctly yet.
3. Download and unzip `Themer.zip` on your computer, then open the extracted `Themer` folder.
4. Open the `Apps` folder from the extracted ZIP and copy the complete `Themer.nanoapp` folder into the iPod's `Apps` folder. Then open the `Data` folder from the extracted ZIP and copy the complete `Themer` folder into the iPod's `Data` folder.
5. Eject the iPod using **Finder** or **Safely Remove Hardware**. Wait until it is no longer mounted before disconnecting it.
6. Return to the **Home Screen**. Themer should appear as an app icon. If the Home Screen has not refreshed, open **Settings** and return to **Home**.
7. Open Themer once, wait until its menu appears, then restart the iPod. This turns on the parts that work outside the app: icons, wallpaper and the Home Screen arrangement.

### To update from version 5 or an earlier build of 5.1:

1. Copy only the new `Themer.nanoapp` folder into the iPod's `Apps` folder and replace the old one. Copy the whole folder: the previews of the stock icons and wallpapers are separate files in it now. Do not copy the `Data` folder from the ZIP: replacing the one on the iPod would delete your wallpapers, icons and settings.
2. Eject the iPod, open Themer once, wait until its menu appears, then restart the iPod.

Themer adds its parts to `/Library/resident.hbapp` when it is opened. It keeps a copy of the previous file next to it (`resident.hbapp.themer-v10.bak` or `resident.hbapp.themer-home.bak`). After you reinstall or update NanoApps, open Themer and restart again.

## To add Wallpapers

1. Connect the iPod to your computer and open it in **Finder** (Mac) or **File Explorer** (Windows).
2. Open `/Data/Themer/Wallpapers`.
3. Copy supported `.png`, `.bmp` or `.jpg` files into the `Wallpapers` folder. For BMP images, use uncompressed 24-bit or 32-bit. For JPEG, use normal (RGB or grayscale) pictures, not CMYK.
4. Eject the iPod safely.
5. In Themer, tap **Wallpapers**, choose an image, adjust its crop with pinch and drag, then tap **Apply**. Tap **Cancel** to leave the wallpaper unchanged.

## To add App Icons

1. Connect the iPod to your computer and open it in **Finder** (Mac) or **File Explorer** (Windows).
2. Open `/Data/Themer/Icons`.
3. Copy supported `.png` or `.bmp` files into the `Icons` folder. For BMP images, use uncompressed 24-bit or 32-bit. JPEG is not supported yet.
4. Eject the iPod safely.
5. In Themer, tap **App Icons**, choose an icon you want to change, then tap **Apply**. Tap **Cancel** to leave the app icons unchanged.

## To create Icon Packs

1. Connect the iPod to your computer and open it in **Finder** (Mac) or **File Explorer** (Windows), then open `/Data/Themer/Icons`.
2. Create a new folder inside `/Data/Themer/Icons`.
3. Put supported `.png` or `.bmp` icon files inside that folder and rename each file to match the target app name (for example, `Music.png` or `Themer.png`). For BMP images, use uncompressed 24-bit or 32-bit.
4. Eject the iPod safely and wait until it is no longer mounted before disconnecting it.

## To use Icon Packs

1. Open **Themer** on your iPod.
2. Tap **App Icons**, then select **Choose Icon Pack**.
3. Choose the folder with the icon pack you want to use, then tap **Apply**. Tap **Cancel** to leave the app icons unchanged.

## Home Screen arrangement

Arrange your apps as usual. The arrangement is saved every time you change it and comes back after a restart, there is nothing to set up. Open Themer once after installing or updating it, then restart the iPod to turn this on.

- When you delete an app, the apps after it move up.
- New apps are added at the end.
- If you chose a startup default in the Layouts app, that is used until you move an app. Layouts ignores changes during the first 30 seconds or so after startup, and every change restarts that wait, so give it a moment before moving anything. Your saved layouts are not changed.

## Deleted apps

When an app has been gone for two startups in a row, Themer deletes its themed icon and its folder in `/Data` (the one with the app's name), **including saved games and other files in it**. To keep them, copy the folder to your computer before deleting the app.

These folders are never deleted: `Notes`, `Paint`, `Passwords`, `Contacts`, `Calendar`, `Reminders`, `Wallet`, `Books`, `CountdownDays`, `Themer`, `Settings`, `Tethering` and `HomeSnapshots`.

## What does "image too large" or "black icon" mean?

If you try to open a wallpaper and see `This image is too large to open`, or an image shows up as a black icon, try using a lower resolution or smaller file size, or delete some existing wallpapers or icons.

This is caused by iPod limitations, not Themer itself.

Resetting a wallpaper or icons gives back the original pictures at once, but the iPod gets the memory of the replaced ones back only after a restart.

## Build

Themer is written in C and uses the NanoApps SDK and LVGL.

Install GNU Make, the ARM bare metal toolchain (`arm-none-eabi-gcc`, `arm-none-eabi-ar`, `arm-none-eabi-objcopy`, `arm-none-eabi-size`), Python 3 and `patch`.

Install Python dependencies in a virtual environment:

```sh
python3 -m pip install pyelftools Pillow
```

From the repository root, run:

```sh
make -C themer
```

The app is written to `themer/build/themer.hbapp`.

The first build also compiles LVGL, with only the parts Themer uses (`LV_SMALL` in `build-support/sdk/hb_app.mk`). The app Makefile applies the included LodePNG patch when needed.

## Package

After building, run from the repository root:

```sh
PYTHONPATH=build-support/tools python3 -c "from package_app import package_app; package_app('themer')"
```

The package is written to `build/packages/themer.zip`.

Extract the app folder into `Apps` on a compatible iPod and eject it safely.

## Source layout

```text
themer/          Main Themer source, metadata and app icon
  bundle/        Files copied into Themer.nanoapp: previews of the stock icons and wallpapers
  home_order/    Home Screen add-on: arrangement and deleted apps
  tests/         Tests that run on a computer
build-support/
  sdk/           NanoApps SDK and build support
  lvgl/          LVGL source with the included LodePNG changes
  tools/         Build and packaging scripts and dependencies
```

Start with [themer.c](themer/themer.c) for the main menu, wallpapers and system colors.

[themer_icons.c](themer/themer_icons.c) contains the icon browser and icon pack UI.

[themer_v4_patcher.c](themer/themer_v4_patcher.c) adds Themer's parts to `/Library/resident.hbapp`.

[home_order.c](themer/home_order/home_order.c) is one of them. It is built into the app as `themer/home_order_extension.h`; run `make -C themer/home_order` after changing it. Its layout code is based on Layouts for [NanoApps](https://github.com/nfzerox/NanoApps).

The iPod loads an app, its variables included, as one block of memory and does not open it when no free block is that large. Themer needs about 420 KB. To keep it there, do not add large static buffers: [themer_memory.h](themer/themer_memory.h) explains where pictures go instead.

Run the tests with `python3 themer/tests/test_patcher.py` and, with `unicorn` installed, `python3 themer/tests/test_home_order.py` and `python3 themer/tests/test_app.py`. The last one runs the app you built in an emulator, checks what its screens show and how much memory they use, and takes a few minutes.

## Credits and license

Created by [@ZanuZoss](https://zanuzoss.website/).

See [Contributors](contributors.md) and [LICENSE](LICENSE) for attribution requirements.

Themer uses [NanoApps](https://github.com/nfzerox/NanoApps) and [LVGL](https://github.com/lvgl/lvgl).

Third party code and artwork retain their own licenses and rights. Check redistribution rights for embedded Apple artwork before publishing.

LVGL notices are in `build-support/lvgl/LICENCE.txt` and `build-support/lvgl/COPYRIGHTS.md`.

## Contributions

Contributions are welcome.

Feel free to open an issue or submit a pull request if you find a bug, have an idea or want to improve something.

Please make sure your changes build successfully before submitting a pull request.

## Questions and help

For more questions or help, join the [NanoApps Discord server](https://discord.gg/ynSRFhjQyX).

<br>

<p align="center">
  <a href="https://napps.store/app/themer-7fc4fc">
    <img src="Assets/Themer-88x31.gif" alt="Themer">
  </a>
</p>

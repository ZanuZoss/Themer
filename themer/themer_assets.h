#ifndef THEMER_ASSETS_H
#define THEMER_ASSETS_H

#include <stdint.h>

typedef struct {
    uint32_t id;
    const uint8_t *png;
    uint32_t size;
} themer_png_asset_t;

typedef struct {
    uint32_t id;
    const uint8_t *rgb565a;
    uint32_t size;
} themer_icon_asset_t;

extern const themer_icon_asset_t themer_native_icons[];
extern const uint32_t themer_native_icon_count;
extern const themer_png_asset_t themer_default_wallpapers[];
extern const uint32_t themer_default_wallpaper_count;

#endif

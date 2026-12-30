APP_NAME := themer
SRCS     := themer.c themer_icons.c themer_memory.c png_lodepng.c themer_jpg.c themer_branding.c themer_font12.c themer_v4_patcher.c
LV_SURFACE := 1
LV_SMALL := 1
SDK_DIR := ../build-support/sdk
REPO_DIR := ../build-support
include ../build-support/sdk/hb_app.mk

# The row-streaming decoder calls into this patched LodePNG inflater. Applying
# it automatically prevents builds from silently falling back to full-frame
# inflation (which caused PNG errors 58 and 83 on the Nano).
.PHONY: themer_lodepng_prepare
themer_lodepng_prepare:
	@if ! grep -q 'themer_stream_active' ../build-support/lvgl/src/libs/lodepng/lodepng.c; then \
		patch -d ../lvgl -p1 < nanoapps-lodepng.patch; \
	fi

$(BUILD)/$(APP_NAME).reloc.elf: themer_lodepng_prepare

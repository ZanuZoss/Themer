/* Include LVGL's bundled Montserrat 12 font in Themer without enabling it
 * globally for every NanoApps target */
#include "lvgl/lvgl.h"
#undef LV_FONT_MONTSERRAT_12
#define LV_FONT_MONTSERRAT_12 1
#include "../build-support/lvgl/src/font/lv_font_montserrat_12.c"

/* A small JPEG decoder (baseline and progressive) that decodes at 1/8, 1/4, 1/2 or full size, so big pictures
 * need little memory. */
#ifndef THEMER_JPG_H
#define THEMER_JPG_H

#include <stdint.h>

enum { THEMER_JPG_OK = 0, THEMER_JPG_BAD = -1, THEMER_JPG_UNSUPPORTED = -2, THEMER_JPG_NO_MEMORY = -3 };

typedef struct {
    uint32_t w, h;          /* as stored */
    int orient;             /* EXIF orientation 1..8 */
} themer_jpg_info_t;

int themer_jpg_info(const uint8_t *file, uint32_t size, themer_jpg_info_t *out);

/* Decodes at n/8 size (n = 1, 2, 4, 8). Rows of RGBA, ceil(w * n / 8) wide, are handed to `row` top to bottom. */
int themer_jpg_decode(const uint8_t *file, uint32_t size, int n,
                      void (*row)(void *context, const uint8_t *rgba, uint32_t y), void *context);

#endif

/* Row by row PNG decoding (png_lodepng.c): no picture is ever held in memory whole. */
#ifndef THEMER_PNG_H
#define THEMER_PNG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    unsigned color_type;
    unsigned bitdepth;
    unsigned palette_count;
    unsigned key_defined;
    unsigned key_r, key_g, key_b;
    unsigned char palette[1024];
} themer_png_mode_t;

/* One row of the picture, or of one pass of an interlaced picture: pixel i is at column x_start + i * x_step. */
typedef void (*themer_png_row_callback)(const unsigned char *row, unsigned row_index,
                                        unsigned width, unsigned x_start,
                                        unsigned y_start, unsigned x_step,
                                        unsigned y_step, const themer_png_mode_t *mode,
                                        void *context);

#define THEMER_PNG_WINDOW 65536u    /* the decoder's largest allocation, unless a row is larger */

/* Collapses consecutive IDAT chunks in place; the row decoder needs a single one. */
bool themer_png_join_idat(uint8_t *file, uint32_t *size);
unsigned themer_lodepng_decode_rows(const unsigned char *input, size_t input_size,
                                    themer_png_mode_t *mode,
                                    themer_png_row_callback callback, void *context);
void themer_lodepng_raw_pixel(const unsigned char *pixels, size_t index,
                              const themer_png_mode_t *source,
                              unsigned char rgba[4]);

#endif

/*
 * App-local LodePNG decoder. NanoApps disables LVGL's shared PNG decoder to
 * keep every app small, so Themer compiles only the decoder into its own app.
 * LodePNG's temporary buffers use the OS heap; its LVGL decoder returns an
 * owned draw buffer, which Themer reads and destroys after resampling.
 */
#include "lvgl/lvgl.h"
#include "hb_heap.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#undef LV_USE_LODEPNG
#define LV_USE_LODEPNG 1
#define LODEPNG_NO_COMPILE_ENCODER
#define LODEPNG_NO_COMPILE_DISK
#define LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS
#define LODEPNG_NO_COMPILE_ALLOCATORS
/* App only switch: let decodeGeneric return its unfiltered buffer directly */
unsigned themer_lodepng_raw_output = 0;
unsigned themer_lodepng_stream_output = 0;
unsigned char themer_lodepng_stream_window[65536];
size_t themer_lodepng_stream_total = 0;
unsigned themer_lodepng_stream_error = 0;
void (*themer_lodepng_stream_consumer)(const unsigned char *, size_t) = NULL;
#include "../build-support/lvgl/src/libs/lodepng/lodepng.c"

typedef struct {
    uint32_t magic;
    uint32_t size;
    uint32_t reserved[2];
} themer_lodepng_alloc_t;

#define THEMER_LODEPNG_ALLOC_MAGIC 0x4c504e47u

typedef struct {
    unsigned color_type;
    unsigned bitdepth;
    unsigned palette_count;
    unsigned key_defined;
    unsigned key_r, key_g, key_b;
    unsigned char palette[1024];
} themer_png_mode_t;

void *lodepng_malloc(size_t size)
{
    if (size > UINT32_MAX - sizeof(themer_lodepng_alloc_t)) return NULL;
    themer_lodepng_alloc_t *block =
        (themer_lodepng_alloc_t *)hb_os_alloc((uint32_t)(sizeof(*block) + size));
    if (!block) return NULL;
    block->magic = THEMER_LODEPNG_ALLOC_MAGIC;
    block->size = (uint32_t)size;
    block->reserved[0] = block->reserved[1] = 0;
    return block + 1;
}

void *lodepng_realloc(void *ptr, size_t new_size)
{
    if (!ptr) return lodepng_malloc(new_size);
    themer_lodepng_alloc_t *old = (themer_lodepng_alloc_t *)ptr - 1;
    if (old->magic != THEMER_LODEPNG_ALLOC_MAGIC) return NULL;
    void *next = lodepng_malloc(new_size);
    if (!next) return NULL;
    size_t copy = old->size < new_size ? old->size : new_size;
    memcpy(next, ptr, copy);
    lodepng_free(ptr);
    return next;
}

void lodepng_free(void *ptr)
{
    if (!ptr) return;
    themer_lodepng_alloc_t *block = (themer_lodepng_alloc_t *)ptr - 1;
    if (block->magic != THEMER_LODEPNG_ALLOC_MAGIC) return;
    block->magic = 0;
    hb_os_free(block);
}

/* Decode native, non interlaced PNG pixels. The caller samples these directly
 * into the 240x432 target, so source images never need a second RGBA copy */
unsigned themer_lodepng_decode_raw(const unsigned char *input,
                                   size_t input_size,
                                   unsigned char **pixels,
                                   unsigned *width,
                                   unsigned *height,
                                   themer_png_mode_t *mode)
{
    LodePNGState state;
    unsigned error;
    *pixels = NULL;
    *width = *height = 0;
    memset(mode, 0, sizeof(*mode));
    if (input_size < 29u || input[28] != 0u) return 82u;
    lodepng_state_init(&state);
    state.decoder.color_convert = 0;
    themer_lodepng_raw_output = 1;
    error = lodepng_decode(pixels, width, height, &state, input, input_size);
    themer_lodepng_raw_output = 0;
    if (!error) {
        mode->color_type = state.info_png.color.colortype;
        mode->bitdepth = state.info_png.color.bitdepth;
        mode->key_defined = state.info_png.color.key_defined;
        mode->key_r = state.info_png.color.key_r;
        mode->key_g = state.info_png.color.key_g;
        mode->key_b = state.info_png.color.key_b;
        if (state.info_png.color.colortype == LCT_PALETTE) {
            if (!state.info_png.color.palette || state.info_png.color.palettesize > 256u) {
                error = 82u;
            } else {
                mode->palette_count = state.info_png.color.palettesize;
                memcpy(mode->palette, state.info_png.color.palette,
                       mode->palette_count * 4u);
            }
        }
    }
    lodepng_state_cleanup(&state);
    if (error && *pixels) {
        lodepng_free(*pixels);
        *pixels = NULL;
    }
    return error;
}

void themer_lodepng_raw_pixel(const unsigned char *pixels, size_t index,
                              const themer_png_mode_t *source,
                              unsigned char rgba[4])
{
    LodePNGColorMode mode;
    memset(&mode, 0, sizeof(mode));
    mode.colortype = (LodePNGColorType)source->color_type;
    mode.bitdepth = source->bitdepth;
    mode.palette = (unsigned char *)source->palette;
    mode.palettesize = source->palette_count;
    mode.key_defined = source->key_defined;
    mode.key_r = source->key_r;
    mode.key_g = source->key_g;
    mode.key_b = source->key_b;
    getPixelColorRGBA8(&rgba[0], &rgba[1], &rgba[2], &rgba[3], pixels,
                       index, &mode);
}

typedef void (*themer_png_row_callback)(const unsigned char *row, unsigned row_index,
                                        unsigned width, unsigned x_start,
                                        unsigned y_start, unsigned x_step,
                                        unsigned y_step, const themer_png_mode_t *mode,
                                        void *context);

typedef struct {
    unsigned width, height, row_index, pass_index, pass_count;
    unsigned interlaced, bpp;
    unsigned pass_width[7], pass_height[7];
    size_t row_bytes, row_pos;
    unsigned filter, bytewidth;
    unsigned char *current, *previous;
    const themer_png_mode_t *mode;
    themer_png_row_callback callback;
    void *context;
    unsigned adler_a, adler_b;
} themer_png_stream_state;

static themer_png_stream_state *themer_active_stream;

static void themer_stream_consume_png(const unsigned char *data, size_t size)
{
    themer_png_stream_state *stream = themer_active_stream;
    if (!stream || themer_lodepng_stream_error) return;
    for (size_t i = 0; i < size; ++i) {
        while (stream->pass_index < stream->pass_count &&
               (!stream->pass_width[stream->pass_index] ||
                !stream->pass_height[stream->pass_index])) {
            ++stream->pass_index;
            stream->row_index = 0;
            stream->row_pos = 0;
            memset(stream->previous, 0, stream->row_bytes);
        }
        if (stream->pass_index >= stream->pass_count) {
            themer_lodepng_stream_error = 91u;
            return;
        }
        stream->row_bytes = ((size_t)stream->pass_width[stream->pass_index] *
                             stream->bpp + 7u) / 8u;
        unsigned value = data[i];
        stream->adler_a += value;
        if (stream->adler_a >= 65521u) stream->adler_a -= 65521u;
        stream->adler_b += stream->adler_a;
        if (stream->adler_b >= 65521u) stream->adler_b -= 65521u;
        if (stream->row_pos == 0) {
            stream->filter = value;
            stream->row_pos = 1;
            continue;
        }
        stream->current[stream->row_pos - 1u] = (unsigned char)value;
        ++stream->row_pos;
        if (stream->row_pos == stream->row_bytes + 1u) {
            unsigned error = unfilterScanline(stream->current, stream->current,
                stream->row_index ? stream->previous : NULL,
                stream->bytewidth, stream->filter, stream->row_bytes);
            if (error) {
                themer_lodepng_stream_error = error;
                return;
            }
            unsigned x_start = stream->interlaced ? ADAM7_IX[stream->pass_index] : 0u;
            unsigned y_start = stream->interlaced ?
                ADAM7_IY[stream->pass_index] + stream->row_index * ADAM7_DY[stream->pass_index] :
                stream->row_index;
            unsigned x_step = stream->interlaced ? ADAM7_DX[stream->pass_index] : 1u;
            unsigned y_step = stream->interlaced ? ADAM7_DY[stream->pass_index] : 1u;
            stream->callback(stream->current, stream->row_index,
                             stream->pass_width[stream->pass_index], x_start, y_start,
                             x_step, y_step, stream->mode, stream->context);
            unsigned char *swap = stream->previous;
            stream->previous = stream->current;
            stream->current = swap;
            ++stream->row_index;
            stream->row_pos = 0;
            if (stream->row_index >= stream->pass_height[stream->pass_index]) {
                ++stream->pass_index;
                stream->row_index = 0;
                stream->row_pos = 0;
                if (stream->pass_index < stream->pass_count)
                    memset(stream->previous, 0, stream->row_bytes);
            }
        }
    }
}

static void themer_copy_png_mode(themer_png_mode_t *out, const LodePNGColorMode *in)
{
    memset(out, 0, sizeof(*out));
    out->color_type = in->colortype;
    out->bitdepth = in->bitdepth;
    out->key_defined = in->key_defined;
    out->key_r = in->key_r;
    out->key_g = in->key_g;
    out->key_b = in->key_b;
    if (in->colortype == LCT_PALETTE && in->palette && in->palettesize <= 256u) {
        out->palette_count = in->palettesize;
        memcpy(out->palette, in->palette, out->palette_count * 4u);
    }
}

/* Stream unfiltered scanlines through a small DEFLATE window and row buffers.
 * This lets Themer resize a large PNG without ever allocating a full source image */
unsigned themer_lodepng_decode_rows(const unsigned char *input, size_t input_size,
                                    themer_png_mode_t *mode,
                                    themer_png_row_callback callback, void *context)
{
    LodePNGState state;
    themer_png_stream_state stream;
    unsigned width = 0, height = 0, error;
    const unsigned char *idat = NULL;
    size_t idat_size = 0;
    if (!input || input_size < 33u || !callback) return 27u;
    lodepng_state_init(&state);
    error = lodepng_inspect(&width, &height, &state, input, input_size);
    if (error) { lodepng_state_cleanup(&state); return error; }
    for (size_t pos = 8u; pos + 12u <= input_size;) {
        const unsigned char *chunk = input + pos;
        uint32_t length = lodepng_chunk_length(chunk);
        if ((size_t)length > input_size - pos - 12u) { error = 30u; break; }
        const unsigned char *type = chunk + 4u;
        if (memcmp(type, "IDAT", 4u) == 0) {
            if (idat) { error = 30u; break; }
            if (lodepng_chunk_check_crc(chunk)) { error = 57u; break; }
            idat = chunk + 8u;
            idat_size = length;
        } else if (memcmp(type, "PLTE", 4u) == 0 || memcmp(type, "tRNS", 4u) == 0) {
            error = lodepng_inspect_chunk(&state, pos, input, input_size);
            if (error) break;
        } else if (memcmp(type, "IHDR", 4u) != 0 && memcmp(type, "IEND", 4u) != 0 &&
                   (type[0] & 0x20u) == 0) {
            error = 69u;
            break;
        }
        if (memcmp(type, "IEND", 4u) == 0) break;
        pos += (size_t)length + 12u;
        error = 0;
    }
    if (!error && (!idat || idat_size < 6u)) error = 30u;
    if (!error && state.info_png.color.colortype == LCT_PALETTE &&
        !state.info_png.color.palette) error = 106u;
    if (!error && ((idat[0] & 0x0fu) != 8u ||
        (((unsigned)idat[0] << 8u) | idat[1]) % 31u != 0u || (idat[1] & 0x20u))) error = 24u;
    if (!error) themer_copy_png_mode(mode, &state.info_png.color);
    unsigned bpp = !error ? lodepng_get_bpp(&state.info_png.color) : 0u;
    size_t row_bytes = bpp ? ((size_t)width * bpp + 7u) / 8u : 0u;
    size_t expected_size = 0;
    unsigned passw[7] = {0}, passh[7] = {0};
    size_t filter_start[8], padded_start[8], pass_start[8];
    unsigned interlaced = !error && state.info_png.interlace_method == 1u;
    unsigned pass_count = interlaced ? 7u : 1u;
    if (!error) {
        if (interlaced) {
            Adam7_getpassvalues(passw, passh, filter_start, padded_start, pass_start,
                                width, height, bpp);
        } else {
            passw[0] = width;
            passh[0] = height;
        }
        for (unsigned pass = 0; pass < pass_count; ++pass) {
            size_t pass_row = ((size_t)passw[pass] * bpp + 7u) / 8u;
            expected_size += (pass_row + 1u) * passh[pass];
            if (pass_row > row_bytes) row_bytes = pass_row;
        }
    }
    unsigned char *row0 = NULL, *row1 = NULL;
    if (!error && (!row_bytes || row_bytes > 65536u)) error = 92u;
    if (!error) {
        row0 = (unsigned char *)lodepng_malloc(row_bytes);
        row1 = (unsigned char *)lodepng_malloc(row_bytes);
        if (!row0 || !row1) error = 83u;
    }
    if (!error) {
        memset(row0, 0, row_bytes);
        memset(row1, 0, row_bytes);
        memset(&stream, 0, sizeof(stream));
        stream.width = width;
        stream.height = height;
        stream.pass_count = pass_count;
        stream.interlaced = interlaced;
        stream.bpp = bpp;
        memcpy(stream.pass_width, passw, sizeof(passw));
        memcpy(stream.pass_height, passh, sizeof(passh));
        stream.row_bytes = row_bytes;
        stream.bytewidth = bpp < 8u ? 1u : (bpp + 7u) / 8u;
        stream.current = row0;
        stream.previous = row1;
        stream.mode = mode;
        stream.callback = callback;
        stream.context = context;
        stream.adler_a = 1u;
        themer_active_stream = &stream;
        themer_lodepng_stream_consumer = themer_stream_consume_png;
        themer_lodepng_stream_output = 1u;
        unsigned char *unused = NULL;
        size_t inflated_size = 0;
        error = lodepng_inflate(&unused, &inflated_size, idat + 2u, idat_size - 6u,
                                &lodepng_default_decompress_settings);
        themer_lodepng_stream_output = 0u;
        themer_lodepng_stream_consumer = NULL;
        themer_active_stream = NULL;
        if (!error && themer_lodepng_stream_error) error = themer_lodepng_stream_error;
        uint32_t expected_adler = ((uint32_t)idat[idat_size - 4u] << 24u) |
            ((uint32_t)idat[idat_size - 3u] << 16u) |
            ((uint32_t)idat[idat_size - 2u] << 8u) | idat[idat_size - 1u];
        uint32_t actual_adler = (stream.adler_b << 16u) | stream.adler_a;
        if (!error && actual_adler != expected_adler) error = 58u;
        if (!error && (inflated_size != expected_size ||
                       stream.pass_index != pass_count || stream.row_pos != 0u)) error = 91u;
    }
    if (row0) lodepng_free(row0);
    if (row1) lodepng_free(row1);
    lodepng_state_cleanup(&state);
    return error;
}

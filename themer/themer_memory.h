/* Themer's picture memory, and drawing without a copy of the screen.
 *
 * The nano loads the app as one block, together with all its static variables, and refuses to open it when no gap
 * in the heap is that large. So nothing big is static here. Each screen keeps its pictures in one block instead,
 * sized for what it shows. LVGL apps are not told when they quit; the resident frees exactly this one block for
 * them, so any other allocation has to be freed before the function that made it returns. */
#ifndef THEMER_MEMORY_H
#define THEMER_MEMORY_H

#include "hb_heap.h"
#include "lvgl/lvgl.h"

/* Replaces the screen's block, moving its first `keep` bytes. NULL when memory is short: with keep the old block is
 * still there, without it there is none. */
uint8_t *themer_block_resize(uint32_t size, uint32_t keep);
void themer_block_free(void);

/* Writes `count` pixels of row y from column x, as 0xffRRGGBB. */
typedef void (*themer_row_fn)(uint32_t y, uint32_t x, uint32_t count, uint32_t *out);

/* In an LV_EVENT_DRAW_MAIN callback: lets `row` write the object's visible part straight into the display buffer. */
void themer_draw_rows(lv_event_t *event, themer_row_fn row);

#endif

/* See themer_memory.h. */
#include "themer_memory.h"

#include <string.h>

void themer_block_free(void)
{
    void *block = HB_APP_AUX_BLOCK;
    HB_APP_AUX_BLOCK = 0;
    hb_os_free(block);
}

uint8_t *themer_block_resize(uint32_t size, uint32_t keep)
{
    if (!keep) themer_block_free();         /* the old and the new one need not fit together */
    uint8_t *block = hb_os_alloc(size);
    if (!block) return 0;
    if (keep) memcpy(block, HB_APP_AUX_BLOCK, keep);
    themer_block_free();
    HB_APP_AUX_BLOCK = block;
    return block;
}

void themer_draw_rows(lv_event_t *event, themer_row_fn row)
{
    lv_layer_t *layer = lv_event_get_layer(event);
    const lv_area_t *clip = &layer->_clip_area;
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    int32_t x1 = LV_MAX(area.x1, clip->x1), x2 = LV_MIN(area.x2, clip->x2);
    int32_t y1 = LV_MAX(area.y1, clip->y1), y2 = LV_MIN(area.y2, clip->y2);
    if (x1 > x2) return;
    /* What lies below has to be in the buffer first */
    while (layer->draw_task_head) lv_draw_dispatch();
    for (int32_t y = y1; y <= y2; ++y)
        row((uint32_t)(y - area.y1), (uint32_t)(x1 - area.x1), (uint32_t)(x2 - x1 + 1),
            lv_draw_layer_go_to_xy(layer, x1 - layer->buf_area.x1, y - layer->buf_area.y1));
}

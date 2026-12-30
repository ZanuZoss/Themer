/* home_layout.h: read, compare and rebuild the Home Screen order in IconState.plist.
 * Pure functions on buffers, adapted from NanoApps' Layouts app (hb_home_snapshot.c). Not reentrant. */
#ifndef HOME_LAYOUT_H
#define HOME_LAYOUT_H

#include <stdint.h>

#define HOME_MAX_ITEMS  128u
#define HOME_MAX_PAGES  128u
#define HOME_MAX_ID     63u

/* Whether the Home Screen knows this app ID. `id` is not terminated. */
typedef int (*home_known_fn)(void *context, const char *id, uint32_t length);
/* The index-th app NanoApps registered, or 0 past the last one. */
typedef const char *(*home_app_fn)(void *context, uint32_t index);

/* A complete plist with a readable, non-empty icon list. */
int home_layout_valid(const uint8_t *xml, uint32_t size);
int home_layout_same(const uint8_t *a, uint32_t a_size, const uint8_t *b, uint32_t b_size);
/* Whether the apps found in both lists appear in a different order or are split into pages differently.
 * Adding or removing apps alone does not count. */
int home_layout_rearranged(const uint8_t *before, uint32_t before_size, const uint8_t *after, uint32_t after_size);
/* Whether `xml` lists every ID of `other` that `known` accepts. */
int home_layout_covers(const uint8_t *xml, uint32_t size, const uint8_t *other, uint32_t other_size,
                       home_known_fn known, void *context);

/* The saved layout, made to fit what is installed now: IDs that are gone are dropped and everything after them moves
 * up; apps the saved layout does not have go to the end, first those in `current`, then the registered ones.
 * Without anything missing, the saved pages stay as they are. Returns the size, or 0 if it cannot be done;
 * with output = 0 it only measures. */
uint32_t home_layout_merge(const uint8_t *saved, uint32_t saved_size, const uint8_t *current, uint32_t current_size,
                           home_known_fn known, home_app_fn app, void *context, uint32_t per_page,
                           uint8_t *output, uint32_t capacity);

#endif

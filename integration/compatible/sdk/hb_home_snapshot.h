#ifndef HB_HOME_SNAPSHOT_H
#define HB_HOME_SNAPSHOT_H

#include <stdint.h>

typedef int (*hb_home_snapshot_lookup_fn)(void *context, const char *id,
                                           uint32_t length);
typedef const char *(*hb_home_snapshot_catalog_fn)(void *context, uint32_t index);

int hb_home_snapshot_xml_validate(const uint8_t *xml, uint32_t size,
                                  hb_home_snapshot_lookup_fn lookup,
                                  void *context);
int hb_home_snapshot_xml_same_order(const uint8_t *left, uint32_t left_size,
                                    const uint8_t *right, uint32_t right_size);

/* Compact missing IDs, then append current and registered IDs in order.
 * A NULL output calculates the required size. */
uint32_t hb_home_snapshot_xml_reconcile(
    const uint8_t *snapshot, uint32_t snapshot_size,
    const uint8_t *current, uint32_t current_size,
    hb_home_snapshot_lookup_fn lookup, void *context, uint32_t per_page,
    hb_home_snapshot_catalog_fn catalog,
    uint8_t *output, uint32_t capacity);

/* Construct a layout from a legacy order.txt and current plist metadata. */
uint32_t hb_home_snapshot_xml_from_order(
    const uint8_t *current, uint32_t current_size,
    const char *order, uint32_t order_size, uint32_t per_page,
    uint8_t *output, uint32_t capacity);

#endif

#include "hb_home_snapshot.h"
#include "hb_home_order.h"

#define HOME_SNAPSHOT_MAX_ITEMS 128u
#define HOME_SNAPSHOT_MAX_PAGES 128u
#define HOME_SNAPSHOT_MAX_ID_LEN 63u

typedef struct {
    uint32_t starts[HOME_SNAPSHOT_MAX_ITEMS];
    uint16_t lengths[HOME_SNAPSHOT_MAX_ITEMS];
    uint16_t page_counts[HOME_SNAPSHOT_MAX_PAGES];
    uint32_t count;
    uint32_t pages;
    uint32_t list_start;
    uint32_t list_end;
} parsed_layout_t;

static int starts_at(const uint8_t *data, uint32_t size, uint32_t at,
                     const char *text, uint32_t text_size)
{
    uint32_t i;
    if (at > size || text_size > size - at)
        return 0;
    for (i = 0; i < text_size; i++)
        if (data[at + i] != (uint8_t)text[i])
            return 0;
    return 1;
}

static int find_text(const uint8_t *data, uint32_t size, uint32_t from,
                     const char *text, uint32_t text_size, uint32_t *found)
{
    uint32_t i;
    if (from > size || text_size > size - from)
        return 0;
    for (i = from; i <= size - text_size; i++) {
        if (starts_at(data, size, i, text, text_size)) {
            *found = i;
            return 1;
        }
    }
    return 0;
}

static void skip_space(const uint8_t *data, uint32_t size, uint32_t *at)
{
    while (*at < size && (data[*at] == ' ' || data[*at] == '\t' ||
                          data[*at] == '\r' || data[*at] == '\n'))
        (*at)++;
}

static int valid_id_char(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

static int parse_layout(const uint8_t *xml, uint32_t size,
                        parsed_layout_t *layout)
{
    static const char key[] = "<key>sbIconList</key>";
    static const char open_array[] = "<array>";
    static const char close_array[] = "</array>";
    static const char open_string[] = "<string>";
    static const char close_string[] = "</string>";
    uint32_t key_at, at;

    layout->count = 0;
    layout->pages = 0;
    if (!xml || !size ||
        !find_text(xml, size, 0, key, sizeof key - 1u, &key_at))
        return 0;
    at = key_at + sizeof key - 1u;
    skip_space(xml, size, &at);
    if (!starts_at(xml, size, at, open_array, sizeof open_array - 1u))
        return 0;
    at += sizeof open_array - 1u;
    layout->list_start = at;

    for (;;) {
        uint32_t page_start;
        skip_space(xml, size, &at);
        if (starts_at(xml, size, at, close_array, sizeof close_array - 1u)) {
            layout->list_end = at;
            return layout->count > 0u && layout->pages > 0u;
        }
        if (layout->pages >= HOME_SNAPSHOT_MAX_PAGES ||
            !starts_at(xml, size, at, open_array, sizeof open_array - 1u))
            return 0;
        at += sizeof open_array - 1u;
        page_start = layout->count;

        for (;;) {
            uint32_t string_start, string_end, i;
            uint32_t length;
            skip_space(xml, size, &at);
            if (starts_at(xml, size, at, close_array, sizeof close_array - 1u)) {
                if (layout->count == page_start)
                    return 0;
                layout->page_counts[layout->pages++] =
                    (uint16_t)(layout->count - page_start);
                at += sizeof close_array - 1u;
                break;
            }
            if (layout->count >= HOME_SNAPSHOT_MAX_ITEMS ||
                !starts_at(xml, size, at, open_string, sizeof open_string - 1u))
                return 0;
            string_start = at + sizeof open_string - 1u;
            if (!find_text(xml, size, string_start, close_string,
                           sizeof close_string - 1u, &string_end))
                return 0;
            length = string_end - string_start;
            if (!length || length > HOME_SNAPSHOT_MAX_ID_LEN)
                return 0;
            for (i = 0; i < length; i++)
                if (!valid_id_char(xml[string_start + i]))
                    return 0;
            for (i = 0; i < layout->count; i++) {
                uint32_t j;
                if (layout->lengths[i] != length)
                    continue;
                for (j = 0; j < length &&
                     xml[layout->starts[i] + j] == xml[string_start + j]; j++) {}
                if (j == length)
                    return 0;
            }
            layout->starts[layout->count] = string_start;
            layout->lengths[layout->count] = (uint16_t)length;
            layout->count++;
            at = string_end + sizeof close_string - 1u;
        }
    }
}

int hb_home_snapshot_xml_validate(const uint8_t *xml, uint32_t size,
                                  hb_home_snapshot_lookup_fn lookup,
                                  void *context)
{
    parsed_layout_t layout;
    uint32_t i;
    if (!lookup || !parse_layout(xml, size, &layout))
        return 0;
    for (i = 0; i < layout.count; i++) {
        if (!lookup(context, (const char *)xml + layout.starts[i],
                    layout.lengths[i]))
            return 0;
    }
    return 1;
}

int hb_home_snapshot_xml_same_order(const uint8_t *left, uint32_t left_size,
                                    const uint8_t *right, uint32_t right_size)
{
    parsed_layout_t a, b;
    uint32_t i;
    if (!parse_layout(left, left_size, &a) ||
        !parse_layout(right, right_size, &b) ||
        a.count != b.count || a.pages != b.pages)
        return 0;
    for (i = 0; i < a.pages; i++)
        if (a.page_counts[i] != b.page_counts[i])
            return 0;
    for (i = 0; i < a.count; i++) {
        uint32_t j;
        if (a.lengths[i] != b.lengths[i])
            return 0;
        for (j = 0; j < a.lengths[i] &&
             left[a.starts[i] + j] == right[b.starts[i] + j]; j++) {}
        if (j != a.lengths[i])
            return 0;
    }
    return 1;
}

static int append_part(uint8_t *output, uint32_t capacity, uint32_t *used,
                       const void *part, uint32_t length)
{
    const uint8_t *bytes = (const uint8_t *)part;
    if (length > UINT32_MAX - *used ||
        (output && (*used > capacity || length > capacity - *used)))
        return 0;
    if (output)
        for (uint32_t i = 0; i < length; i++)
            output[*used + i] = bytes[i];
    *used += length;
    return 1;
}

static int append_icon(uint8_t *output, uint32_t capacity, uint32_t *used,
                       const uint8_t *id, uint32_t length, uint32_t per_page,
                       uint32_t *page_items, uint32_t *pages)
{
    static const char page_open[] = "<array>";
    static const char page_close[] = "</array>";
    static const char id_open[] = "<string>";
    static const char id_close[] = "</string>";
    if (!*page_items) {
        if (++*pages > HOME_SNAPSHOT_MAX_PAGES ||
            !append_part(output, capacity, used, page_open, sizeof page_open - 1u))
            return 0;
    }
    if (!append_part(output, capacity, used, id_open, sizeof id_open - 1u) ||
        !append_part(output, capacity, used, id, length) ||
        !append_part(output, capacity, used, id_close, sizeof id_close - 1u))
        return 0;
    if (++*page_items == per_page) {
        if (!append_part(output, capacity, used, page_close, sizeof page_close - 1u))
            return 0;
        *page_items = 0;
    }
    return 1;
}

static int layout_contains(const uint8_t *xml, const parsed_layout_t *layout,
                           const char *id, uint32_t length)
{
    for (uint32_t i = 0; i < layout->count; i++) {
        uint32_t j = 0;
        if (layout->lengths[i] != length)
            continue;
        while (j < length && xml[layout->starts[i] + j] == (uint8_t)id[j])
            j++;
        if (j == length)
            return 1;
    }
    return 0;
}

uint32_t hb_home_snapshot_xml_reconcile(
    const uint8_t *snapshot, uint32_t snapshot_size,
    const uint8_t *current, uint32_t current_size,
    hb_home_snapshot_lookup_fn lookup, void *context, uint32_t per_page,
    hb_home_snapshot_catalog_fn catalog,
    uint8_t *output, uint32_t capacity)
{
    parsed_layout_t saved, now;
    uint8_t present[HOME_SNAPSHOT_MAX_ITEMS];
    uint32_t used = 0, total = 0, page_items = 0, pages = 0, missing = 0;
    uint32_t catalog_count = 0;
    static const char page_close[] = "</array>";

    if (!lookup || !catalog || !per_page || per_page > HOME_SNAPSHOT_MAX_ITEMS ||
        !parse_layout(snapshot, snapshot_size, &saved) ||
        !parse_layout(current, current_size, &now))
        return 0;
    for (;;) {
        const char *id = catalog(context, catalog_count);
        uint32_t length = 0;
        if (!id)
            break;
        if (catalog_count >= HOME_SNAPSHOT_MAX_ITEMS)
            return 0;
        while (length <= HOME_SNAPSHOT_MAX_ID_LEN && id[length]) {
            if (!valid_id_char((uint8_t)id[length]))
                return 0;
            length++;
        }
        if (!length || length > HOME_SNAPSHOT_MAX_ID_LEN ||
            !lookup(context, id, length))
            return 0;
        for (uint32_t i = 0; i < catalog_count; i++) {
            const char *other = catalog(context, i);
            uint32_t j = 0;
            while (j < length && other[j] && other[j] == id[j])
                j++;
            if (j == length && !other[j])
                return 0;
        }
        catalog_count++;
    }
    for (uint32_t i = 0; i < saved.count; i++) {
        present[i] = lookup(context, (const char *)snapshot + saved.starts[i],
                            saved.lengths[i]) != 0;
        if (present[i])
            total++;
        else
            missing++;
    }
    if (!append_part(output, capacity, &used, snapshot,
                     missing ? saved.list_start : saved.list_end))
        return 0;
    if (missing) {
        for (uint32_t i = 0; i < saved.count; i++) {
            if (present[i] &&
                !append_icon(output, capacity, &used, snapshot + saved.starts[i],
                             saved.lengths[i], per_page, &page_items, &pages))
                return 0;
        }
    } else {
        pages = saved.pages;
    }
    for (uint32_t i = 0; i < now.count; i++) {
        if (layout_contains(snapshot, &saved,
                            (const char *)current + now.starts[i],
                            now.lengths[i]) ||
            !lookup(context, (const char *)current + now.starts[i],
                    now.lengths[i]))
            continue;
        if (++total > HOME_SNAPSHOT_MAX_ITEMS ||
            !append_icon(output, capacity, &used, current + now.starts[i],
                         now.lengths[i], per_page, &page_items, &pages))
            return 0;
    }
    for (uint32_t i = 0; i < catalog_count; i++) {
        const char *id = catalog(context, i);
        uint32_t length = 0;
        while (id[length])
            length++;
        if (layout_contains(snapshot, &saved, id, length) ||
            layout_contains(current, &now, id, length))
            continue;
        if (++total > HOME_SNAPSHOT_MAX_ITEMS ||
            !append_icon(output, capacity, &used, (const uint8_t *)id,
                         length, per_page, &page_items, &pages))
            return 0;
    }
    if (!total)
        return 0;
    if (page_items && !append_part(output, capacity, &used, page_close,
                                    sizeof page_close - 1u))
        return 0;
    if (!append_part(output, capacity, &used, snapshot + saved.list_end,
                     snapshot_size - saved.list_end))
        return 0;
    return used;
}

uint32_t hb_home_snapshot_xml_from_order(
    const uint8_t *current, uint32_t current_size,
    const char *order, uint32_t order_size, uint32_t per_page,
    uint8_t *output, uint32_t capacity)
{
    parsed_layout_t layout;
    uint16_t starts[HOME_SNAPSHOT_MAX_ITEMS], lengths[HOME_SNAPSHOT_MAX_ITEMS];
    uint32_t count, used = 0, page_items = 0, pages = 0;
    static const char page_close[] = "</array>";

    if (!per_page || per_page > HOME_SNAPSHOT_MAX_ITEMS ||
        !parse_layout(current, current_size, &layout) ||
        !(count = hb_home_order_parse_lines(order, order_size, starts, lengths,
                                           HOME_SNAPSHOT_MAX_ITEMS,
                                           HOME_SNAPSHOT_MAX_ID_LEN + 1u)) ||
        !append_part(output, capacity, &used, current, layout.list_start))
        return 0;
    for (uint32_t i = 0; i < count; i++) {
        if (!append_icon(output, capacity, &used,
                         (const uint8_t *)order + starts[i], lengths[i],
                         per_page, &page_items, &pages))
            return 0;
    }
    if (page_items && !append_part(output, capacity, &used, page_close,
                                    sizeof page_close - 1u))
        return 0;
    if (!append_part(output, capacity, &used, current + layout.list_end,
                     current_size - layout.list_end))
        return 0;
    return used;
}

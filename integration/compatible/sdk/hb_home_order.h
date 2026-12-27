#ifndef HB_HOME_ORDER_H
#define HB_HOME_ORDER_H

#include <stdbool.h>
#include <stdint.h>

static inline uint32_t hb_home_order_parse_lines(const char *data,
                                                 uint32_t size,
                                                 uint16_t *starts,
                                                 uint16_t *lengths,
                                                 uint32_t max_items,
                                                 uint32_t max_id_len)
{
    uint32_t start = 0, count = 0;

    if (!data || !starts || !lengths || !size || size > UINT16_MAX ||
        !max_items || max_id_len < 2)
        return 0;

    for (uint32_t i = 0; i <= size; i++) {
        uint32_t end, len;
        if (i < size && data[i] != '\n')
            continue;
        if (i == size && start == size)
            break;
        end = i;
        if (end > start && data[end - 1] == '\r')
            end--;
        len = end - start;
        if (!len || len >= max_id_len || count >= max_items)
            return 0;
        for (uint32_t j = start; j < end; j++) {
            unsigned char c = (unsigned char)data[j];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
                return 0;
        }
        for (uint32_t j = 0; j < count; j++) {
            if (lengths[j] != len)
                continue;
            uint32_t k = 0;
            while (k < len && data[starts[j] + k] == data[start + k])
                k++;
            if (k == len)
                return 0;
        }
        starts[count] = (uint16_t)start;
        lengths[count] = (uint16_t)len;
        count++;
        start = i + 1u;
    }

    return count;
}

#endif

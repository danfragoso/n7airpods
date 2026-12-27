#ifndef NANO_STOCK_VOLUME_EVENT_H
#define NANO_STOCK_VOLUME_EVENT_H

#include <stdint.h>

static inline int stock_volume_hex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static inline int stock_volume_event(const char response[7], const char device[18],
                                     uint32_t volume, uint8_t peer[6])
{
    static const char changed[7] = "change";
    if (!response || !device || !peer || volume > 127u) return 0;
    for (unsigned i = 0; i < sizeof changed; i++)
        if (response[i] != changed[i]) return 0;
    for (unsigned i = 0; i < 6u; i++) {
        int hi = stock_volume_hex(device[i * 3u]);
        if (hi < 0) return 0;
        int lo = stock_volume_hex(device[i * 3u + 1u]);
        if (lo < 0 || (i < 5u && device[i * 3u + 2u] != ':'))
            return 0;
        peer[i] = (uint8_t)((hi << 4) | lo);
    }
    return device[17] == '\0' || device[17] == ' ';
}

#endif

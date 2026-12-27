#ifndef NANO_AVRCP_VOLUME_H
#define NANO_AVRCP_VOLUME_H

#include <stdint.h>

#define AVRCP_VOLUME_SYNC_PATH "/Apps/Data/avrcp-volume-sync.on"
#define STOCK_VOLUME_SYNC_OFF_PATH "/Apps/Data/airpods-stock-volume-sync.off"

typedef struct avrcp_volume_notification {
    uint8_t response;
    uint8_t volume;
} avrcp_volume_notification_t;

static inline int avrcp_volume_is_changed(const avrcp_volume_notification_t *notification)
{
    return notification && notification->response == 0x0du;
}

static inline uint32_t avrcp_volume_to_native(uint8_t volume, uint32_t maximum)
{
    if (!maximum) return 0;
    return ((uint32_t)volume * maximum + 63u) / 127u;
}

static inline uint8_t avrcp_volume_from_native(uint32_t volume, uint32_t maximum)
{
    if (!maximum) return 0;
    if (volume > maximum) volume = maximum;
    return (uint8_t)((volume * 127u + maximum / 2u) / maximum);
}

static inline int avrcp_volume_should_propagate(uint32_t remote_update, uint32_t route)
{
    return !remote_update && route == 5u;
}

/* The caller must first verify the AVCTP profile ID is AVRCP (0x110e). */
static inline int avrcp_volume_notification(const uint8_t *p, unsigned n, uint8_t avctp,
                                            avrcp_volume_notification_t *notification)
{
    if (!p || !notification || n != 12u || (avctp & 0x0fu) != 0x02u ||
        (p[0] != 0x0du && p[0] != 0x0fu) || p[1] != 0x48u || p[2] != 0u ||
        p[3] != 0u || p[4] != 0x19u || p[5] != 0x58u || p[6] != 0x31u ||
        p[7] != 0u || p[8] != 0u || p[9] != 2u || p[10] != 0x0du || p[11] > 0x7fu)
        return 0;
    notification->response = p[0];
    notification->volume = p[11];
    return 1;
}

static inline int avrcp_absolute_volume(const uint8_t *p, unsigned n, uint8_t avctp,
                                       uint8_t *volume)
{
    if (!p || !volume || n != 11u ||
        !((p[0] == 0x00u && (avctp & 0x0fu) == 0x00u) ||
          (p[0] == 0x09u && (avctp & 0x0fu) == 0x02u)) ||
        p[1] != 0x48u || p[2] != 0u || p[3] != 0u ||
        p[4] != 0x19u || p[5] != 0x58u || p[6] != 0x50u ||
        p[7] != 0u || p[8] != 0u || p[9] != 1u || p[10] > 0x7fu)
        return 0;
    *volume = p[10];
    return 1;
}

#endif

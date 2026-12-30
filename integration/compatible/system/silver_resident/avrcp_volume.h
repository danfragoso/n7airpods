#ifndef NANO_AVRCP_VOLUME_H
#define NANO_AVRCP_VOLUME_H

#include <stdint.h>

#define AVRCP_VOLUME_SYNC_PATH "/Apps/Data/avrcp-volume-sync.on"
#define STOCK_VOLUME_SYNC_OFF_PATH "/Apps/Data/airpods-stock-volume-sync.off"

typedef struct avrcp_volume_notification {
    uint8_t response;
    uint8_t volume;
} avrcp_volume_notification_t;

typedef struct avrcp_absolute_volume_response {
    uint8_t label;
    uint8_t volume;
} avrcp_absolute_volume_response_t;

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

/* The AirPods' 0..127 covers the iPod's whole scale, never just the part below the volume limit: otherwise
 * an iPod standing at its limit would ask the AirPods for full volume. */
#define AVRCP_NATIVE_FULL 256u

/* The highest AirPods volume that stays within a limit on the iPod's scale. */
static inline uint8_t avrcp_volume_cap(uint32_t limit)
{
    return limit >= AVRCP_NATIVE_FULL ? 127u : (uint8_t)(limit * 127u / AVRCP_NATIVE_FULL);
}

/* What to ask the AirPods for at an iPod volume, and what to set on the iPod for an AirPods volume. */
static inline uint8_t avrcp_volume_limited(uint32_t volume, uint32_t limit)
{
    uint8_t cap = avrcp_volume_cap(limit), v = avrcp_volume_from_native(volume, AVRCP_NATIVE_FULL);
    return v < cap ? v : cap;
}
static inline uint32_t avrcp_volume_native_limited(uint8_t volume, uint32_t limit)
{
    uint32_t v = avrcp_volume_to_native(volume, AVRCP_NATIVE_FULL);
    return v < limit ? v : limit;
}

static inline int avrcp_volume_should_propagate(uint32_t remote_update, uint32_t route,
                                                uint32_t stock_apply_task,
                                                uint32_t current_task)
{
    return !remote_update && route == 5u &&
           (!stock_apply_task || (current_task && stock_apply_task != current_task));
}

static inline int avrcp_volume_sender_task_matches(uint32_t receiver_task, uint32_t sender_task)
{
    return receiver_task != 0u && receiver_task == sender_task;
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

static inline int avrcp_absolute_volume_response(const uint8_t *p, unsigned n,
                                                uint8_t avctp,
                                                avrcp_absolute_volume_response_t *response)
{
    uint8_t volume;
    if (!p || !response || n != 11u || p[0] != 0x09u || (avctp & 0x0fu) != 0x02u ||
        !avrcp_absolute_volume(p, n, avctp, &volume))
        return 0;
    response->label = (uint8_t)(avctp >> 4);
    response->volume = volume;
    return 1;
}

static inline int avrcp_absolute_volume_response_matches(
    uint32_t expected_cid, uint8_t expected_label, uint8_t expected_volume,
    uint32_t cid, const avrcp_absolute_volume_response_t *response)
{
    return response && expected_cid == cid && expected_label == response->label &&
           expected_volume == response->volume;
}

static inline int avrcp_absolute_volume_response_packet(
    const uint8_t *p, unsigned n, avrcp_absolute_volume_response_t *response)
{
    if (!p || !response || n != 14u || (p[0] & 0x0cu) ||
        p[1] != 0x11u || p[2] != 0x0eu)
        return 0;
    return avrcp_absolute_volume_response(p + 3, n - 3u, p[0], response);
}

#endif

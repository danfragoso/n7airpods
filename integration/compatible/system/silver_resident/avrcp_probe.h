#ifndef NANO_AVRCP_PROBE_H
#define NANO_AVRCP_PROBE_H

#include <stdint.h>
#include "avrcp_volume.h"

/* Publish only AVCTP/AVRCP headers and volume parameters, never media metadata. */
static int avrcp_probe_payload(const uint8_t *p, unsigned n, uint8_t avctp,
                               uint32_t *header, uint32_t *detail)
{
    unsigned pdu = 0xffu, event = 0xffu, volume = 0xffu;
    if (n < 3u || n > 1021u) return 0;
    if (p[2] == 0 && n >= 10u && p[3] == 0x00u && p[4] == 0x19u && p[5] == 0x58u) {
        unsigned plen = ((unsigned)p[8] << 8) | p[9];
        pdu = p[6];
        if (p[7] == 0u && pdu == 0x31u && plen >= 1u && plen <= n - 10u) {
            avrcp_volume_notification_t notification;
            event = p[10];
            if (avrcp_volume_notification(p, n, avctp, &notification))
                volume = notification.volume;
        } else if (pdu == 0x50u) {
            uint8_t absolute_volume;
            if (avrcp_absolute_volume(p, n, avctp, &absolute_volume))
                volume = absolute_volume;
        }
    } else if (p[2] == 0x7cu && n >= 5u && p[4] <= 16u &&
               n == 5u + p[4]) {
        pdu = 0x7cu;
        event = p[3];
        volume = p[4];
    }
    *header = ((n + 3u) << 16) | ((uint32_t)avctp << 8) | p[0];
    *detail = ((uint32_t)p[2] << 24) | (pdu << 16) | (event << 8) | volume;
    return 1;
}

static int avrcp_probe_packet(const uint8_t *p, unsigned n, uint32_t *header, uint32_t *detail)
{
    if (n < 6u || n > 1024u || (p[0] & 0x0cu) || p[1] != 0x11u || p[2] != 0x0eu)
        return 0;
    return avrcp_probe_payload(p + 3, n - 3u, p[0], header, detail);
}

static int avrcp_probe_play_pause(const uint8_t *p, unsigned n, uint8_t *key)
{
    if (!p || !key || n != 8u || (p[0] & 0x0fu) ||
        p[1] != 0x11u || p[2] != 0x0eu ||
        p[3] != 0u || p[4] != 0x48u || p[5] != 0x7cu || p[7] != 0u)
        return 0;
    unsigned operation = p[6] & 0x7fu;
    if (operation != 0x44u && operation != 0x46u) return 0;
    *key = p[6];
    return 1;
}

#endif

/* aap_handoff - who gets the AirPods when several devices are connected to them.
 *
 * Pure decisions and packet encoding: no firmware calls, so tools/test_aap_handoff.c runs it on the
 * desktop. aap_transport.c feeds it received messages and performs the actions it returns.
 *
 * Policy: the last device where play was pressed gets the AirPods. Pressing play on the nano claims them
 * once. When another device takes them, the AirPods pause the nano themselves, so the nano accepts it and
 * stays quiet until play is pressed again. It must never answer a takeover with a new claim: that is what
 * makes two devices fight (recorded with an iPhone, 2026-12-29).
 *
 * Wire facts (opcodes, field order, dictionary keys) are from LibrePods' protocol work; no code copied.
 * The routing payload is one 0x01 byte followed by an OPACK dictionary.
 */
#ifndef AAP_HANDOFF_H
#define AAP_HANDOFF_H

#include <stdint.h>
#include <string.h>

#define HOFF_DEVICES      8u
#define HOFF_FRAME_MAX    176u
#define HOFF_CTL_OWNS     0x06u
#define HOFF_SRC_CALL     1u
#define HOFF_STOP_MS      1500u     /* a gap between tracks is not a stop */

typedef struct {
    uint8_t addr[HOFF_DEVICES][6];  /* devices the AirPods know, the nano included */
    uint8_t link[HOFF_DEVICES];     /* 0 not connected, 1 connecting, 2 connected (from recordings) */
    uint8_t count;
    uint8_t src[6];                 /* device the AirPods play from */
    uint8_t src_type;               /* 0 none, 1 call, 2 media */
    uint8_t lost;                   /* counts "another device took the AirPods" messages */
} hoff_rx_t;

typedef enum {
    HOFF_NONE,
    HOFF_CLAIM,                     /* take the AirPods */
    HOFF_CONCEDE,                   /* another device has them: drop anything not sent yet */
    HOFF_INFORM,                    /* a device joined: tell it the nano is streaming */
    HOFF_STOPPED                    /* the nano stopped: tell the others it is not streaming */
} hoff_action_t;

typedef struct {
    uint8_t started, playing, holding, lost_seen, told_count;
    uint8_t told[HOFF_DEVICES][6];
    uint32_t stop_ms;               /* when playback was first seen stopped, 0 = it has not been */
    uint8_t pressed;                /* set by the caller: play was pressed shortly before the first step */
} hoff_state_t;

static inline int hoff_find(const hoff_rx_t *rx, const uint8_t *addr)
{
    for (unsigned i = 0; i < rx->count; i++)
        if (!memcmp(rx->addr[i], addr, 6)) return (int)i;
    return -1;
}

static inline int hoff_has(const uint8_t *p, unsigned len, const char *text, uint8_t next)
{
    unsigned n = (unsigned)strlen(text);
    for (unsigned i = 0; i + n <= len; i++)
        if (!memcmp(p + i, text, n) && i + n < len && p[i + n] == next) return 1;
    return 0;
}

/* Returns 1 if the message mattered. Anything malformed leaves rx untouched. */
static inline int hoff_receive(hoff_rx_t *rx, const uint8_t *p, unsigned len)
{
    if (len < 8u || p[5]) return 0;
    if (p[4] == 0x2eu && len >= 9u) {
        unsigned n = p[8];
        if (n > HOFF_DEVICES || len < 9u + n * 8u) return 0;
        for (unsigned i = 0; i < n; i++) {
            memcpy(rx->addr[i], p + 9u + i * 8u, 6);
            rx->link[i] = p[15u + i * 8u];
        }
        rx->count = (uint8_t)n;
        return 1;
    }
    if (p[4] == 0x0eu && len >= 13u) {
        for (unsigned i = 0; i < 6u; i++) rx->src[i] = p[11u - i];
        rx->src_type = p[12];
        return 1;
    }
    if (p[4] == 0x09u && p[6] == HOFF_CTL_OWNS) {
        if (p[7] == 0) rx->lost++;
        return 1;
    }
    if (p[4] == 0x11u && len > 14u) {
        if (hoff_has(p + 12, len - 12u, "audioRoutingSetOwnershipToFalse", 1)) rx->lost++;
        return 1;
    }
    return 0;
}

/* Another device is joining. The AirPods keep two, so this is what pushes the nano out. */
static inline int hoff_joining(const hoff_rx_t *rx, const uint8_t *self)
{
    for (unsigned i = 0; i < rx->count; i++)
        if (rx->link[i] == 1u && memcmp(rx->addr[i], self, 6)) return 1;
    return 0;
}

static inline int hoff_untold(const hoff_state_t *s, const hoff_rx_t *rx, const uint8_t *self)
{
    for (unsigned i = 0; i < rx->count; i++) {
        unsigned j = 0;
        if (rx->link[i] != 2u || !memcmp(rx->addr[i], self, 6)) continue;
        while (j < s->told_count && memcmp(s->told[j], rx->addr[i], 6)) j++;
        if (j == s->told_count) return 1;
    }
    return 0;
}

static inline void hoff_note_told(hoff_state_t *s, const hoff_rx_t *rx)
{
    s->told_count = 0;
    for (unsigned i = 0; i < rx->count; i++)
        if (rx->link[i] == 2u) memcpy(s->told[s->told_count++], rx->addr[i], 6);
}

/* A device that left has to be told again when it comes back. */
static inline void hoff_forget_left(hoff_state_t *s, const hoff_rx_t *rx)
{
    unsigned n = 0;
    for (unsigned j = 0; j < s->told_count; j++) {
        int i = hoff_find(rx, s->told[j]);
        if (i < 0 || rx->link[i] != 2u) continue;
        if (n != j) memcpy(s->told[n], s->told[j], 6);
        n++;
    }
    s->told_count = (uint8_t)n;
}

/* Call when playback starts or stops, when a message arrives, and until a stop has been reported. `self` is
 * the nano's own address; until the AirPods list it, the nano cannot tell itself from the others. */
static inline hoff_action_t hoff_step(hoff_state_t *s, const hoff_rx_t *rx, const uint8_t *self,
                                      int playing, uint32_t now)
{
    if (hoff_find(rx, self) < 0) return HOFF_NONE;
    int first = !s->started;
    s->started = 1;

    if (s->holding && s->lost_seen != rx->lost) {
        s->holding = 0;
        return HOFF_CONCEDE;
    }
    if (!playing) {
        if (!s->playing) return HOFF_NONE;
        if (s->holding) {
            if (!s->stop_ms) s->stop_ms = now | 1u;
            if ((int32_t)(now - s->stop_ms) < (int32_t)HOFF_STOP_MS) return HOFF_NONE;
        }
        int held = s->holding;
        s->playing = s->holding = 0;
        s->stop_ms = 0;
        return held ? HOFF_STOPPED : HOFF_NONE;
    }
    s->stop_ms = 0;
    if (!s->playing) {                                  /* play was pressed */
        int other = rx->src_type && memcmp(rx->src, self, 6);
        s->playing = 1;
        /* Not during a call, nor when the nano was already playing as the control channel came up while
         * another device had the AirPods, unless pressing play is what brought the AirPods back. */
        if (other && ((first && !s->pressed) || rx->src_type == HOFF_SRC_CALL)) return HOFF_NONE;
        s->holding = 1;
        s->lost_seen = rx->lost;
        hoff_note_told(s, rx);
        return HOFF_CLAIM;
    }
    hoff_forget_left(s, rx);
    if (s->holding && hoff_untold(s, rx, self)) {
        hoff_note_told(s, rx);
        return HOFF_INFORM;
    }
    return HOFF_NONE;
}

/* ---- packets ---- */
typedef struct { uint8_t *p; unsigned n; } hoff_out_t;

static inline void hoff_put(hoff_out_t *o, uint8_t b)
{
    if (o->n < HOFF_FRAME_MAX) o->p[o->n] = b;
    o->n++;
}
static inline void hoff_str(hoff_out_t *o, const char *s)   /* OPACK: 0x40 + length, up to 32 */
{
    hoff_put(o, (uint8_t)(0x40u + strlen(s)));
    while (*s) hoff_put(o, (uint8_t)*s++);
}
static inline void hoff_score(hoff_out_t *o)                /* OPACK int16 301 */
{
    hoff_put(o, 0x31); hoff_put(o, 0x2d); hoff_put(o, 0x01);
}
static inline void hoff_begin(hoff_out_t *o, uint8_t *buf, const uint8_t *target, unsigned pairs)
{
    static const uint8_t head[6] = { 4, 0, 4, 0, 0x10, 0 };
    o->p = buf; o->n = 0;
    for (unsigned i = 0; i < 6u; i++) hoff_put(o, head[i]);
    for (unsigned i = 0; i < 6u; i++) hoff_put(o, target[5u - i]);
    hoff_put(o, 0); hoff_put(o, 0);                         /* length, filled in by hoff_end */
    hoff_put(o, 0x01);
    hoff_put(o, (uint8_t)(0xe0u + pairs));                  /* OPACK dictionary */
}
static inline unsigned hoff_end(hoff_out_t *o)
{
    if (o->n > HOFF_FRAME_MAX) return 0;
    o->p[12] = (uint8_t)(o->n - 14u);
    o->p[13] = 0;
    return o->n;
}

/* Ask `target` to let go of the AirPods. buf holds HOFF_FRAME_MAX bytes; returns the length. */
static inline unsigned hoff_hijack(uint8_t *buf, const uint8_t *target)
{
    hoff_out_t o;
    hoff_begin(&o, buf, target, 5);
    hoff_str(&o, "localscore"); hoff_put(&o, 0x30); hoff_put(&o, 100);
    hoff_str(&o, "reason"); hoff_str(&o, "Hijackv2");
    hoff_str(&o, "audioRoutingScore"); hoff_score(&o);
    hoff_str(&o, "audioRoutingSetOwnershipToFalse"); hoff_put(&o, 0x01);
    hoff_str(&o, "remotescore"); hoff_put(&o, 0xa5);        /* back-reference to the 301 above */
    return hoff_end(&o);
}

/* Tell `target` whether the nano is streaming. */
static inline unsigned hoff_media(uint8_t *buf, const uint8_t *target, const uint8_t *self, int streaming)
{
    static const char hex[] = "0123456789ABCDEF";
    char mac[18];
    for (unsigned i = 0; i < 6u; i++) {
        mac[i * 3u] = hex[self[i] >> 4];
        mac[i * 3u + 1u] = hex[self[i] & 15u];
        mac[i * 3u + 2u] = i < 5u ? ':' : 0;
    }
    hoff_out_t o;
    hoff_begin(&o, buf, target, 5);
    hoff_str(&o, "PlayingApp"); hoff_str(&o, streaming ? "com.apple.Music" : "NA");
    hoff_str(&o, "HostStreamingState"); hoff_str(&o, streaming ? "YES" : "NO");
    hoff_str(&o, "btAddress"); hoff_str(&o, mac);
    hoff_str(&o, "btName"); hoff_str(&o, "iPod");
    hoff_str(&o, "otherDeviceAudioCategory"); hoff_score(&o);
    return hoff_end(&o);
}

#endif

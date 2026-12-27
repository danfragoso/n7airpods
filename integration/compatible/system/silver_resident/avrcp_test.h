#ifndef NANO_AVRCP_TEST_H
#define NANO_AVRCP_TEST_H

#include <stdint.h>

#define AVRCP_TEST_CCB_SIZE 0x88u
#define AVRCP_TEST_MAX_CCB 24u

typedef struct {
    uint32_t armed, deadline, changed_ms, cid, baseline_cid;
    uint8_t peer[6], volume, pending;
    uint8_t baseline_peer[6], baseline_volume, have_baseline;
} avrcp_test_state_t;

typedef struct {
    uint32_t armed, deadline, task, samples;
} avrcp_dispatch_test_t;

enum {
    AVRCP_TEST_IGNORED,
    AVRCP_TEST_BASELINE,
    AVRCP_TEST_READY,
    AVRCP_TEST_WAIT,
    AVRCP_TEST_EXPIRED,
    AVRCP_TEST_SEND
};

static inline int avrcp_dispatch_begin(avrcp_dispatch_test_t *s, uint32_t now,
                                       uint32_t task)
{
    uint32_t expected = 1u;
    if (!__atomic_load_n(&s->armed, __ATOMIC_ACQUIRE)) return AVRCP_TEST_IGNORED;
    if ((int32_t)(now - s->deadline) >= 0) {
        if (__atomic_compare_exchange_n(&s->armed, &expected, 0u, 0,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return AVRCP_TEST_EXPIRED;
        return AVRCP_TEST_IGNORED;
    }
    if (!task) return AVRCP_TEST_WAIT;
    if (!__atomic_compare_exchange_n(&s->armed, &expected, 0u, 0,
                                     __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return AVRCP_TEST_IGNORED;
    __atomic_store_n(&s->task, task, __ATOMIC_RELEASE);
    return AVRCP_TEST_SEND;
}

static inline uint32_t avrcp_dispatch_sample(avrcp_dispatch_test_t *s, uint32_t now)
{
    uint32_t task = __atomic_load_n(&s->task, __ATOMIC_ACQUIRE);
    uint32_t samples = __atomic_load_n(&s->samples, __ATOMIC_RELAXED);
    if (!task || (int32_t)(now - s->deadline) >= 0) return 0;
    while (samples < 8u) {
        if (__atomic_compare_exchange_n(&s->samples, &samples, samples + 1u, 0,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return task;
    }
    return 0;
}

static inline int avrcp_test_observe(avrcp_test_state_t *s, uint32_t now,
                                     unsigned response, unsigned cid, uint8_t volume,
                                     const uint8_t *peer)
{
    if (!__atomic_load_n(&s->armed, __ATOMIC_RELAXED)) return AVRCP_TEST_IGNORED;
    if ((int32_t)(now - s->deadline) >= 0) {
        __atomic_store_n(&s->armed, 0u, __ATOMIC_RELAXED);
        s->pending = 0;
        return AVRCP_TEST_EXPIRED;
    }
    if (response == 0x0du) {
        s->pending = 0;
        int downward = peer && s->have_baseline && cid == s->baseline_cid &&
                       volume > 0u && volume < s->baseline_volume;
        for (unsigned i = 0; downward && i < 6u; i++)
            if (s->baseline_peer[i] != peer[i]) downward = 0;
        s->have_baseline = 0;
        if (!downward) return AVRCP_TEST_WAIT;
        for (unsigned i = 0; i < 6u; i++) s->peer[i] = peer[i];
        s->cid = cid;
        s->volume = volume;
        s->changed_ms = now;
        s->pending = 1u;
        return AVRCP_TEST_READY;
    }
    if (response != 0x0fu)
        return AVRCP_TEST_IGNORED;
    int match = s->pending && peer && cid == s->cid &&
                volume == s->volume && now - s->changed_ms <= 3000u;
    for (unsigned i = 0; match && i < 6u; i++)
        if (s->peer[i] != peer[i]) match = 0;
    s->pending = 0;
    if (match) {
        uint32_t expected = 1u;
        if (!__atomic_compare_exchange_n(&s->armed, &expected, 0u, 0,
                                         __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return AVRCP_TEST_IGNORED;
        return AVRCP_TEST_SEND;
    }
    s->have_baseline = 0;
    if (!peer) return AVRCP_TEST_WAIT;
    for (unsigned i = 0; i < 6u; i++) s->baseline_peer[i] = peer[i];
    s->baseline_cid = cid;
    s->baseline_volume = volume;
    s->have_baseline = 1u;
    return AVRCP_TEST_BASELINE;
}

static inline unsigned avrcp_test_u16(const volatile uint8_t *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static inline uint32_t avrcp_test_u32(const volatile uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int avrcp_test_control_peer(const volatile uint8_t *ccbs, unsigned count,
                                          unsigned cid, uint8_t peer[6])
{
    if (!ccbs || !peer || !count || count > AVRCP_TEST_MAX_CCB ||
        cid > 0xffffu) return 0;

    const volatile uint8_t *control = 0;
    unsigned controls = 0;
    for (unsigned i = 0; i < count; i++) {
        const volatile uint8_t *c = ccbs + i * AVRCP_TEST_CCB_SIZE;
        if (c[0] != 2u || avrcp_test_u16(c + 4) != 0x17u) continue;
        controls++;
        if (avrcp_test_u16(c + 2) == cid) control = c;
    }
    if (controls != 1u || !control) return 0;
    unsigned nonzero = 0;
    for (unsigned j = 0; j < 6u; j++) { peer[j] = control[0x2eu + j]; nonzero |= peer[j]; }
    return nonzero != 0;
}

static inline int avrcp_test_audio_peer(const volatile uint8_t *ccbs, unsigned count,
                                        unsigned cid, uint8_t peer[6])
{
    if (!avrcp_test_control_peer(ccbs, count, cid, peer)) return 0;

    unsigned audio = 0;
    for (unsigned i = 0; i < count; i++) {
        const volatile uint8_t *c = ccbs + i * AVRCP_TEST_CCB_SIZE;
        if (c[0] != 2u) continue;
        unsigned psm = avrcp_test_u16(c + 4);
        if (psm != 0x19u) continue;
        for (unsigned j = 0; j < 6u; j++)
            if (c[0x2eu + j] != peer[j]) return 0;
        audio++;
    }
    return audio > 0u;
}

static inline int avrcp_test_peer(const volatile uint8_t *ccbs, unsigned count,
                                  unsigned cid, uint32_t aap_sink, uint8_t peer[6])
{
    if (!aap_sink || !avrcp_test_audio_peer(ccbs, count, cid, peer)) return 0;

    unsigned owned_aap = 0;
    for (unsigned i = 0; i < count; i++) {
        const volatile uint8_t *c = ccbs + i * AVRCP_TEST_CCB_SIZE;
        if (c[0] != 2u || avrcp_test_u16(c + 4) != 0x1001u) continue;
        for (unsigned j = 0; j < 6u; j++)
            if (c[0x2eu + j] != peer[j]) return 0;
        if (avrcp_test_u32(c + 0x80) != aap_sink) return 0;
        owned_aap++;
    }
    return owned_aap == 1u;
}

static inline void avrcp_test_body(uint8_t body[8], uint8_t volume)
{
    body[0] = 0; body[1] = 0x19; body[2] = 0x58; body[3] = 0x50;
    body[4] = 0; body[5] = 0; body[6] = 1; body[7] = volume;
}

static inline void avrcp_register_volume_body(uint8_t body[12])
{
    body[0] = 0; body[1] = 0x19; body[2] = 0x58; body[3] = 0x31;
    body[4] = 0; body[5] = 0; body[6] = 5; body[7] = 0x0d;
    body[8] = 0; body[9] = 0; body[10] = 0; body[11] = 0;
}

static inline void avrcp_get_capabilities_body(uint8_t body[8])
{
    body[0] = 0; body[1] = 0x19; body[2] = 0x58; body[3] = 0x10;
    body[4] = 0; body[5] = 0; body[6] = 1; body[7] = 3;
}

static inline int avrcp_volume_event_supported(const uint8_t *p, unsigned n,
                                               uint8_t avctp, uint8_t event)
{
    if (!p || (avctp & 0x0fu) != 0x02u || n < 12u ||
        p[0] != 0x0cu || p[1] != 0x48u || p[2] != 0u ||
        p[3] != 0u || p[4] != 0x19u || p[5] != 0x58u ||
        p[6] != 0x10u || p[7] != 0u || p[8] != 0u ||
        p[10] != 3u || p[11] > n - 12u ||
        p[9] != p[11] + 2u || n != p[11] + 12u)
        return -1;
    for (unsigned i = 0; i < p[11]; i++)
        if (p[12u + i] == event) return 1;
    return 0;
}

static inline uint8_t avrcp_test_lower(uint8_t volume)
{
    return volume > 8u ? (uint8_t)(volume - 8u) : 0u;
}

#endif

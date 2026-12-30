/* Desktop tests for integration/compatible/system/silver_resident/aap_handoff.h */
#include "aap_handoff.h"
#include <assert.h>
#include <stdio.h>

static const uint8_t ME[6] = { 2, 0, 0, 0, 0, 1 }, PHONE[6] = { 2, 0, 0, 0, 0, 2 }, MAC[6] = { 2, 0, 0, 0, 0, 3 };
static hoff_rx_t rx;
static hoff_state_t st;
static uint32_t now;

static uint8_t link[3] = { 2, 2, 2 };

static void list(unsigned n)
{
    const uint8_t *all[3] = { ME, PHONE, MAC };
    uint8_t p[64] = { 4, 0, 4, 0, 0x2e, 0, 0, 0, (uint8_t)n };
    for (unsigned i = 0; i < n; i++) { memcpy(p + 9 + i * 8, all[i], 6); p[15 + i * 8] = link[i]; }
    assert(hoff_receive(&rx, p, 9 + n * 8));
}
static void source(const uint8_t *a, uint8_t type)
{
    uint8_t p[13] = { 4, 0, 4, 0, 0x0e, 0 };
    for (int i = 0; i < 6; i++) p[6 + i] = a[5 - i];
    p[12] = type;
    assert(hoff_receive(&rx, p, 13));
}
static void relay(const char *text, uint8_t tail)
{
    uint8_t p[200] = { 4, 0, 4, 0, 0x11, 0 };
    unsigned n = (unsigned)strlen(text);
    memcpy(p + 16, text, n);
    p[16 + n] = tail;
    assert(hoff_receive(&rx, p, 17 + n));
}
/* sent by an iPhone when Apple Music was started there (recorder, 2026-12-29) */
static const char TAKE[] = "\x01\xe6[SmartRoutingKeyShowNearbyUI\x01Jlocalscore1-\x01" "FreasonHHijackv2Q"
    "audioRoutingScore\xa2_audioRoutingSetOwnershipToFalse";
static hoff_action_t step(int playing, uint32_t dt) { now += dt; return hoff_step(&st, &rx, ME, playing, now); }
static void reset(unsigned n)
{
    memset(&rx, 0, sizeof rx); memset(&st, 0, sizeof st);
    now = 0xfffff000u;                          /* the uptime counter wraps during every scenario */
    if (n) list(n);
}

int main(void)
{
    /* unknown self: stay silent */
    reset(0); assert(step(1, 100) == HOFF_NONE);
    list(2); assert(step(1, 100) == HOFF_CLAIM);

    /* one claim per press of play; a gap between tracks is neither a stop nor a press */
    reset(2); assert(step(0, 100) == HOFF_NONE && step(1, 100) == HOFF_CLAIM);
    source(ME, 2);
    for (int i = 0; i < 100; i++) assert(step(1, 1000) == HOFF_NONE);
    assert(step(0, 500) == HOFF_NONE && step(0, 1000) == HOFF_NONE && step(1, 100) == HOFF_NONE);
    assert(step(0, 100) == HOFF_NONE && step(0, 1600) == HOFF_STOPPED && step(0, 1000) == HOFF_NONE);
    assert(step(1, 100) == HOFF_CLAIM);

    /* the recorded fight: the phone takes over while the nano still plays. Never claim back. */
    relay(TAKE, 1); assert(step(1, 10) == HOFF_CONCEDE);
    for (int i = 0; i < 600; i++) {
        if (i % 7 == 0) relay(TAKE, 1);
        source(PHONE, i & 2);
        assert(step(1, 1000) == HOFF_NONE);
    }
    assert(step(0, 10) == HOFF_NONE && step(0, 5000) == HOFF_NONE);
    assert(step(1, 10) == HOFF_CLAIM);          /* until play is pressed again, however soon */

    /* the AirPods' own "you do not own the connection" counts too; owning it does not */
    uint8_t own[11] = { 4, 0, 4, 0, 9, 0, 6, 1 };
    hoff_receive(&rx, own, 11); assert(step(1, 10) == HOFF_NONE);
    own[7] = 0; hoff_receive(&rx, own, 11); assert(step(1, 10) == HOFF_CONCEDE);

    /* losing the AirPods earlier does not void a new claim; false is not a request */
    reset(2); relay(TAKE, 1); assert(step(0, 10) == HOFF_NONE && step(1, 10) == HOFF_CLAIM);
    assert(step(1, 10) == HOFF_NONE); relay(TAKE, 2); assert(step(1, 10) == HOFF_NONE);

    /* a newcomer is told, not pushed out */
    list(3); assert(step(1, 10) == HOFF_INFORM && step(1, 10) == HOFF_NONE);

    /* the list also names devices that are not connected: they are told once they are, each time they are */
    link[2] = 0; reset(3); step(0, 10); assert(step(1, 10) == HOFF_CLAIM && !hoff_joining(&rx, ME));
    link[2] = 1; list(3); assert(step(1, 10) == HOFF_NONE && hoff_joining(&rx, ME) && !hoff_joining(&rx, MAC));
    for (int i = 0; i < 2; i++) {
        link[2] = 2; list(3); assert(step(1, 10) == HOFF_INFORM && step(1, 10) == HOFF_NONE);
        link[2] = 0; list(3); assert(step(1, 10) == HOFF_NONE);
    }
    link[2] = 2;

    /* no claim during a call, nor when the channel comes up mid-song while another device plays */
    reset(2); step(0, 10); source(PHONE, 1); assert(step(1, 10) == HOFF_NONE && step(1, 9000) == HOFF_NONE);
    reset(2); source(PHONE, 2); assert(step(1, 10) == HOFF_NONE && step(1, 9000) == HOFF_NONE);
    assert(step(0, 10) == HOFF_NONE && step(1, 10) == HOFF_CLAIM);
    reset(2); step(0, 10); source(PHONE, 2); assert(step(1, 10) == HOFF_CLAIM);

    /* malformed input */
    reset(2); hoff_rx_t before = rx;
    uint8_t bad[32] = { 4, 0, 4, 0, 0x2e, 0, 0, 0, 3 };
    assert(!hoff_receive(&rx, bad, 32)); bad[8] = 200; assert(!hoff_receive(&rx, bad, 32));
    bad[4] = 0x0e; assert(!hoff_receive(&rx, bad, 12)); assert(!hoff_receive(&rx, bad, 0));
    assert(!memcmp(&rx, &before, sizeof rx));

    /* packets: lengths and the dictionary layout */
    uint8_t f[HOFF_FRAME_MAX];
    unsigned n = hoff_hijack(f, PHONE);
    assert(n == 112 && f[4] == 0x10 && f[6] == 2 && f[11] == 2 && f[12] == 0x62 && f[14] == 1 && f[15] == 0xe5);
    assert(f[16] == 0x4a && !memcmp(f + 17, "localscore\x30\x64\x46reason\x48Hijackv2\x51", 29) && f[n - 1] == 0xa5);
    for (int on = 0; on < 2; on++) {
        n = hoff_media(f, PHONE, ME, on);
        assert(n > 14 && n <= HOFF_FRAME_MAX && f[12] == n - 14 && hoff_has(f, n, "Q02:00:00:00:00:01", 0x46));
        assert(hoff_has(f, n, on ? "HostStreamingStateCYES" : "HostStreamingStateBNO", 0x49));
    }
    puts("handoff: ok");
    return 0;
}

/* Desktop tests for aap_auto.h, the volume limit in avrcp_volume.h, and the reconnect rule in aap_handoff.h */
#include "aap_auto.h"
#include "aap_handoff.h"
#include "avrcp_volume.h"
#include <assert.h>
#include <stdio.h>

static ear_state_t ear;
static uint32_t now;
static ear_action_t e(int l, int r, int playing, int here, uint32_t dt)
{
    now += dt;
    return ear_step(&ear, l, r, playing, here, now);
}
static void worn(void)
{
    memset(&ear, 0, sizeof ear);
    now = 0xfffffc00u;                          /* the uptime wraps during every scenario */
    assert(e(0, 0, 1, 1, 0) == EAR_NONE);
}

static void ears(void)
{
    worn();                                     /* one out, back in */
    assert(e(1, 0, 1, 1, 100) == EAR_PAUSE);
    assert(e(1, 0, 1, 1, 100) == EAR_NONE);     /* the player has not stopped yet */
    assert(e(1, 0, 0, 1, 100) == EAR_NONE);
    assert(e(0, 0, 0, 1, 5000) == EAR_RESUME);
    assert(e(0, 0, 1, 1, 100) == EAR_NONE);

    worn();                                     /* both out, one after the other: both must be back */
    assert(e(0, 1, 1, 1, 100) == EAR_PAUSE);
    assert(e(1, 1, 0, 1, 900) == EAR_NONE);
    assert(e(1, 0, 0, 1, 900) == EAR_NONE);
    assert(e(0, 0, 0, 1, 900) == EAR_RESUME);

    worn();                                     /* the user carries on with one, then takes that out too */
    assert(e(1, 0, 1, 1, 100) == EAR_PAUSE);
    e(1, 0, 0, 1, 100);
    assert(e(1, 0, 1, 1, 2000) == EAR_NONE);
    assert(e(0, 0, 1, 1, 2000) == EAR_NONE);    /* already playing */
    e(1, 0, 1, 1, 100);
    e(1, 0, 0, 1, 100);
    assert(ear.paused == 2);

    worn();                                     /* paused by hand: putting one back must not start music */
    e(0, 0, 0, 1, 100);
    assert(e(2, 0, 0, 1, 100) == EAR_NONE);
    assert(e(0, 0, 0, 1, 100) == EAR_NONE);

    worn();                                     /* another device took over meanwhile */
    assert(e(1, 0, 1, 1, 100) == EAR_PAUSE);
    e(1, 0, 0, 1, 100);
    e(1, 0, 0, 0, 100);
    assert(e(0, 0, 0, 1, 100) == EAR_NONE);

    worn();                                     /* too long ago */
    assert(e(1, 1, 1, 1, 100) == EAR_PAUSE);
    e(1, 1, 0, 1, 100);
    assert(e(0, 0, 0, 1, EAR_RESUME_MS) == EAR_NONE);

    worn();                                     /* not our audio, unknown state, setting off */
    assert(e(1, 1, 1, 0, 100) == EAR_NONE);
    worn();
    assert(e(-1, -1, 1, 1, 100) == EAR_NONE);
    assert(e(1, 1, 1, 1, 100) == EAR_NONE);     /* first report of a new session is only noted */
}

static rejoin_state_t rj;
static int r(int playing, int linked, int allowed, uint32_t ms)      /* attempts over ms */
{
    int n = 0;
    for (uint32_t i = 0; i < ms; i += 100, now += 100) n += rejoin_step(&rj, playing, linked, allowed, now);
    return n;
}

static void rejoin(void)
{
    memset(&rj, 0, sizeof rj); now = 0xffff8000u;
    assert(r(0, 0, 1, 5000) == 0);
    assert(r(1, 0, 1, 1000) == 1);              /* play pressed */
    assert(r(1, 1, 1, 60000) == 0);             /* connected */
    assert(r(1, 0, 1, 60000) == 0);             /* lost while playing: not a press, stay out of the way */
    assert(r(0, 0, 1, 5000) == 0);
    assert(r(1, 0, 1, 120000) == 2);            /* out of reach: one retry, then give up */
    for (int i = 0; i < 20; i++) assert(r(0, 0, 1, 500) + r(1, 0, 1, 3000) == 0);      /* track changes */
    r(0, 0, 1, 5000);
    assert(r(1, 0, 0, 60000) == 0);             /* not allowed */
    r(0, 0, 1, 5000);
    assert(r(1, 1, 1, 60000) == 0);             /* already connected */
    r(0, 0, 1, 5000);
    assert(r(1, 0, 1, 1000) == 1 && r(0, 0, 1, 20000) == 0);    /* paused again: no retry */

    assert(rejoin_was_last(0, 0) && !rejoin_was_last(1, 0) && !rejoin_was_last(0, 1));
}

static void claim_after_rejoin(void)
{
    static const uint8_t me[6] = { 2, 0, 0, 0, 0, 1 }, mac[6] = { 2, 0, 0, 0, 0, 3 };
    hoff_rx_t rx; hoff_state_t st;
    for (int pressed = 0; pressed < 2; pressed++) {
        memset(&rx, 0, sizeof rx); memset(&st, 0, sizeof st);
        rx.count = 2; memcpy(rx.addr[0], me, 6); memcpy(rx.addr[1], mac, 6);
        memcpy(rx.src, mac, 6); rx.src_type = 2;
        st.pressed = (uint8_t)pressed;
        assert(hoff_step(&st, &rx, me, 1, 1000) == (pressed ? HOFF_CLAIM : HOFF_NONE));
    }
}

static void limit(void)
{
    assert(avrcp_volume_cap(256) == 127 && avrcp_volume_cap(191) == 94 && avrcp_volume_cap(25) == 12);
    for (uint32_t lim = 25; lim <= 256; lim++) {
        for (uint32_t v = 0; v <= 256; v++) {
            uint32_t out = avrcp_volume_limited(v, lim);
            assert(out <= avrcp_volume_cap(lim) && out * 256u <= lim * 127u);
            if (v <= lim && avrcp_volume_from_native(v, 256) <= avrcp_volume_cap(lim))
                assert(out == avrcp_volume_from_native(v, 256));
        }
        for (unsigned a = 0; a <= 127; a++) {
            uint32_t in = avrcp_volume_native_limited((uint8_t)a, lim);
            assert(in <= lim);
            if (a <= avrcp_volume_cap(lim)) assert(avrcp_volume_limited(in, lim) == a);    /* no drift */
        }
    }
}

static void file(void)
{
    auto_file_t f = { AUTO_MAGIC, 3, 1, 1, { 1, 2, 3, 4, 5, 6 }, { 0 } };
    assert(sizeof f == 16 && auto_file_ok(&f, 16) && !auto_file_ok(&f, 12));
    f.prefs = 9; assert(!auto_file_ok(&f, 16));
    f.prefs = 0; f.magic++; assert(!auto_file_ok(&f, 16));
}

int main(void)
{
    ears(); rejoin(); claim_after_rejoin(); limit(); file();
    puts("auto: ok");
    return 0;
}

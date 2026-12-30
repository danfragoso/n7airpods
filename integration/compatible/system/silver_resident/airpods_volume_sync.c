#include "hb_sdk.h"
#include "hb_silver_uitask.h"
#include "compat_fixes.h"
#include "airpods_volume_sync.h"
#include "avrcp_volume.h"
#include "stock_volume_event.h"
#include <string.h>

void hb_aap_handoff_wake(void);      /* aap_transport.c */
void hb_aap_auto_poll(void);
int hb_aap_playing_here(void);

/* The small trace ring rolls over quickly; keep a copy on the Bluetooth recorder. */
#define hb_trace_log(t, a, b) do { hb_trace_log((t), (a), (b)); btl_mark((t), (a), (b)); } while (0)

#define AVRCP_DISPATCH_FN 0x084173dcu
#define VOL_SET           0x081e47a8u
#define VOLMGR_GLOBAL     0x08812ce0u
#define VOLMGR_VTABLE     0x087a04b0u
#define BT_AUDIO_ROUTE    5u
#define OUTBOUND_VOLUME_SYNC_PATH "/Apps/Data/airpods-volume-outbound.on"
#define HALF_CONNECT_PATH "/Apps/Data/airpods-volume-half-on-connect.on"
#define AVRCP_VOLUME_LOG_FMT   0x0877cc88u
#define AVRCP_VOLUME_LOG_LR    0x082bc071u
#define AVRCP_VOLUME_LOG_CHANGE 0x082bc20cu
#define AVRCP_VOLUME_LOG_INTERIM 0x082bc214u
#define LIMIT_CHECK_MS 1000u
#define VOLUME_HALF_REQUEST 0xffffffffu

static const uint8_t s_vol_set_stock[10] = {
    0x2d, 0xe9, 0xf0, 0x47, 0x04, 0x46, 0x00, 0x20, 0x02, 0x29
};
static const uint8_t s_stock_volume_log_call[8] = {
    0x87, 0x68, 0x48, 0x46, 0xb8, 0x47, 0x8f, 0xa8
};
static uint8_t s_vol_set_tramp[32] __attribute__((aligned(8)));

typedef int (*vol_set_fn)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef uint32_t (*volmax_fn)(void *);
typedef void (*volmgr_set_fn)(void *, uint32_t, uint32_t);
typedef uint32_t (*dispatch_fn)(void (*)(void *), void *, void *);

static volatile uint32_t s_active;
static volatile uint32_t s_outbound_only;
static volatile uint32_t s_remote_apply_depth;
static volatile uint32_t s_remote_route;
static volatile uint32_t s_peer_version;
static volatile uint32_t s_peer_epoch;
static volatile uint32_t s_peer_cid;
static volatile uint32_t s_peer_word0;
static volatile uint32_t s_peer_word1;
static volatile uint32_t s_peer_valid;
static volatile uint32_t s_bluetooth_task;
static volatile uint32_t s_request_seq;
static volatile uint32_t s_request_volume;
static volatile uint32_t s_request_ms;
static volatile uint32_t s_request_flags;
static volatile uint32_t s_dispatch_pending;
static volatile uint32_t s_notification_state;
static volatile uint32_t s_notification_pending;
static volatile uint32_t s_notification_peer0;
static volatile uint32_t s_notification_peer1;
static volatile uint32_t s_notification_since_ms;
static volatile uint32_t s_capability_state;
static volatile uint32_t s_capability_pending;
static volatile uint32_t s_capability_peer0;
static volatile uint32_t s_capability_peer1;
static volatile uint32_t s_capability_since_ms;
static volatile uint32_t s_last_sent_valid;
static volatile uint32_t s_last_sent_volume;
static volatile uint32_t s_last_sent_peer0;
static volatile uint32_t s_last_sent_peer1;
static volatile uint32_t s_set_inflight;
static volatile uint32_t s_set_inflight_cid;
static volatile uint32_t s_set_inflight_label;
static volatile uint32_t s_set_inflight_volume;
static volatile uint32_t s_set_inflight_ms;
static volatile uint32_t s_half_connect_enabled;
static volatile uint32_t s_half_connect_state;
static volatile uint32_t s_half_connect_generation;
static volatile uint32_t s_half_connect_cid;
static volatile uint32_t s_half_connect_peer0;
static volatile uint32_t s_half_connect_peer1;
static volatile uint32_t s_half_connect_inflight;
static volatile uint32_t s_local_generation;
static volatile uint32_t s_stock_active;
static volatile uint32_t s_stock_write_lock;
static volatile uint32_t s_stock_version;
static volatile uint32_t s_stock_peer0;
static volatile uint32_t s_stock_peer1;
static volatile uint32_t s_stock_cid;
static volatile uint32_t s_stock_volume;
static volatile uint32_t s_stock_received_ms;
static volatile uint32_t s_stock_generation;
static volatile uint32_t s_stock_event_generation;
static volatile uint32_t s_stock_apply_task;
static volatile uint32_t s_stock_rejected_route;
static uint32_t s_stock_consumed;
static volatile uint32_t s_over_limit;      /* the AirPods are louder than the volume limit allows */
static volatile uint32_t s_first_volume;    /* 0x100 | the AirPods' volume as they connected, until applied */
static uint32_t s_limit_ms;

static void half_connect_poll(void);
static void limit_poll(void);

enum {
    VOLUME_REQUEST_SET = 1u,
    VOLUME_REQUEST_REGISTER = 2u,
    VOLUME_REQUEST_CAPABILITIES = 4u
};

enum {
    HALF_IDLE, HALF_WAIT_PEER, HALF_READY, HALF_PENDING, HALF_ACCEPTED, HALF_DONE
};

static uint32_t bytes_word(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void word_bytes(uint32_t word, uint8_t *p)
{
    p[0] = (uint8_t)word;
    p[1] = (uint8_t)(word >> 8);
    p[2] = (uint8_t)(word >> 16);
    p[3] = (uint8_t)(word >> 24);
}

static int peer_store(uint32_t cid, const uint8_t peer[6])
{
    /* Disconnect uses an odd epoch while invalidating peer-dependent state. */
    uint32_t epoch = __atomic_load_n(&s_peer_epoch, __ATOMIC_ACQUIRE);
    if (epoch & 1u) {
        hb_trace_log("AVPEERDS", cid, 0);
        return 0;
    }
    uint32_t version = __atomic_load_n(&s_peer_version, __ATOMIC_ACQUIRE);
    if ((version & 1u) ||
        !__atomic_compare_exchange_n(&s_peer_version, &version, version + 1u, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        hb_trace_log("AVPEERBS", cid, 0);
        return 0;
    }
    __atomic_store_n(&s_peer_cid, cid, __ATOMIC_RELAXED);
    __atomic_store_n(&s_peer_word0, bytes_word(peer), __ATOMIC_RELAXED);
    __atomic_store_n(&s_peer_word1, (uint32_t)peer[4] | ((uint32_t)peer[5] << 8),
                     __ATOMIC_RELAXED);
    __atomic_store_n(&s_peer_valid, 1u, __ATOMIC_RELAXED);
    if (epoch != __atomic_load_n(&s_peer_epoch, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s_peer_valid, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&s_peer_version, version + 2u, __ATOMIC_RELEASE);
        hb_trace_log("AVPEERDS", cid, 0);
        return 0;
    }
    __atomic_store_n(&s_peer_version, version + 2u, __ATOMIC_RELEASE);
    return 1;
}

static int peer_load(uint32_t *cid, uint8_t peer[6])
{
    for (unsigned tries = 0; tries < 4u; tries++) {
        uint32_t epoch = __atomic_load_n(&s_peer_epoch, __ATOMIC_ACQUIRE);
        if (epoch & 1u) return 0;
        uint32_t before = __atomic_load_n(&s_peer_version, __ATOMIC_ACQUIRE);
        if (before & 1u) continue;
        uint32_t c = __atomic_load_n(&s_peer_cid, __ATOMIC_RELAXED);
        uint32_t w0 = __atomic_load_n(&s_peer_word0, __ATOMIC_RELAXED);
        uint32_t w1 = __atomic_load_n(&s_peer_word1, __ATOMIC_RELAXED);
        uint32_t valid = __atomic_load_n(&s_peer_valid, __ATOMIC_RELAXED);
        uint32_t after = __atomic_load_n(&s_peer_version, __ATOMIC_ACQUIRE);
        if (before != after || (after & 1u) ||
            epoch != __atomic_load_n(&s_peer_epoch, __ATOMIC_ACQUIRE)) continue;
        if (!valid || !c) return 0;
        *cid = c;
        word_bytes(w0, peer);
        peer[4] = (uint8_t)w1;
        peer[5] = (uint8_t)(w1 >> 8);
        return 1;
    }
    return 0;
}

static void *volume_manager(void)
{
    uintptr_t manager = *(volatile uintptr_t *)VOLMGR_GLOBAL;
    if (manager < 0x08000000u || manager > 0x0c000000u - 0x70u) return 0;
    if (*(volatile uint32_t *)manager != VOLMGR_VTABLE) return 0;
    return (void *)manager;
}

/* The highest volume allowed, on the iPod's 0..256 scale: Settings > Volume Limit and the lower maximum of
 * iPods sold where the law sets one. The firmware itself applies the Volume Limit only to the headphone jack,
 * so the setting is read directly. */
static uint32_t volume_limit(void *manager)
{
    void *const *vtable = *(void *const *const *)manager;
    uint32_t limit = ((volmax_fn)vtable[0x84u / 4u])(manager);
    if (!limit || limit > 0x10000u) return 0;
    if (limit > AVRCP_NATIVE_FULL) limit = AVRCP_NATIVE_FULL;
    int32_t setting = hb_settings_get_int("Playback.VolumeLimit", 0);
    return setting > 0 && (uint32_t)setting < limit ? (uint32_t)setting : limit;
}

static uint32_t volume_current(void *manager)
{
    return *(volatile uint32_t *)((uint8_t *)manager + 0x6cu);
}

#define VOLMGR_ROUTE(m)     (*(volatile uint8_t *)((uint8_t *)(m) + 100u))
#define VOLMGR_LIMIT(m)     (*(volatile uint32_t *)((uint8_t *)(m) + 0x70u))
#define SET_LIMIT_SLOT      (VOLMGR_VTABLE + 0xa8u)
#define SET_LIMIT_STOCK     0x081e440du
typedef void (*set_limit_fn)(void *, uint32_t);

static int airpods_output(void *manager)
{
    unsigned cid;
    uint8_t peer[6];
    return VOLMGR_ROUTE(manager) == BT_AUDIO_ROUTE && hb_aap_avrcp_find_peer(&cid, peer);
}

/* Settings > Volume Limit calls this when it opens and for every step of its slider. On Bluetooth the firmware
 * sets no limit and saves nothing, so the slider jumped back to the maximum. With AirPods, do what it does for
 * headphones: at least a tenth of the maximum, saved, and applied to the current volume. */
static void set_limit_hook(void *manager, uint32_t limit)
{
    if (!manager || manager != volume_manager() || !airpods_output(manager)) {
        ((set_limit_fn)SET_LIMIT_STOCK)(manager, limit);
        return;
    }
    void *const *vtable = *(void *const *const *)manager;
    uint32_t maximum = ((volmax_fn)vtable[0x84u / 4u])(manager);
    if (limit < maximum / 10u) limit = maximum / 10u;
    if (limit > maximum) limit = maximum;
    VOLMGR_LIMIT(manager) = limit;
    hb_settings_set_int("Playback.VolumeLimit", (int32_t)limit);
    hb_trace_log("AVLIMSET", limit, volume_current(manager));
    ((volmgr_set_fn)vtable[0x74u / 4u])(manager, volume_current(manager), 0u);
}

int stock_volume_sync_init(int earpods_volume_hooked)
{
    volatile uint32_t *slot = (volatile uint32_t *)SET_LIMIT_SLOT;
    if (*slot == SET_LIMIT_STOCK) {
        *slot = (uint32_t)(uintptr_t)&set_limit_hook | 1u;
        __asm__ volatile("dsb sy" : : : "memory");
    }
    if (hb_fs_exists(STOCK_VOLUME_SYNC_OFF_PATH)) return 0;
    if (hb_fs_exists(AVRCP_VOLUME_SYNC_PATH) || hb_fs_exists("/Apps/Data/avrcp-probe.on")) {
        hb_trace_log("AVSTKERR", 1u, 0);
        return 0;
    }
    if (!earpods_volume_hooked || !btlog_block()) {
        hb_trace_log("AVSTKERR", 2u, 0);
        return 0;
    }
    if (memcmp((const void *)AVRCP_VOLUME_LOG_CHANGE, "change", 7u) ||
        memcmp((const void *)AVRCP_VOLUME_LOG_FMT,
               "Received %s notification for absolute volume", 44u) ||
        memcmp((const void *)(AVRCP_VOLUME_LOG_LR - 7u),
               s_stock_volume_log_call, sizeof s_stock_volume_log_call)) {
        hb_trace_log("AVSTKERR", 3u, 0);
        return 0;
    }
    __atomic_store_n(&s_stock_active, 1u, __ATOMIC_RELEASE);
    return 1;
}

void stock_volume_sync_record(const uint32_t *frame)
{
    uint8_t peer[6], current_peer[6];
    unsigned cid;
    if (!__atomic_load_n(&s_stock_active, __ATOMIC_ACQUIRE) ||
        frame[5] != AVRCP_VOLUME_LOG_LR || frame[8] != AVRCP_VOLUME_LOG_FMT ||
        (frame[9] != AVRCP_VOLUME_LOG_CHANGE && frame[9] != AVRCP_VOLUME_LOG_INTERIM) ||
        frame[12] < 0x08000000u || frame[12] > 0x0c000000u - 18u)
        return;
    if (frame[9] == AVRCP_VOLUME_LOG_INTERIM) {     /* as the AirPods connect, and after every change */
        if (frame[10] <= 127u) __atomic_store_n(&s_first_volume, 0x100u | frame[10], __ATOMIC_RELEASE);
        return;
    }
    /* Sample before looking up the channel. A disconnect or a local change
     * during lookup must also invalidate this event, even if the CID is reused. */
    uint32_t generation = __atomic_load_n(&s_stock_generation, __ATOMIC_ACQUIRE);
    if (!stock_volume_event((const char *)(uintptr_t)frame[9],
                            (const char *)(uintptr_t)frame[12], frame[10], peer) ||
        !hb_aap_avrcp_find_peer(&cid, current_peer) ||
        memcmp(peer, current_peer, sizeof peer))
        return;
    if (__atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE)) {
        /* The stem's volume is newer than any Nano value or halfway request still waiting. */
        if (__atomic_load_n(&s_half_connect_state, __ATOMIC_ACQUIRE) != HALF_IDLE)
            __atomic_store_n(&s_half_connect_state, HALF_DONE, __ATOMIC_RELEASE);
        if (__atomic_fetch_and(&s_request_flags, ~VOLUME_REQUEST_SET, __ATOMIC_ACQ_REL) &
            VOLUME_REQUEST_SET)
            hb_trace_log("AVSYNDRP", frame[10], 0);
    }
    if (__atomic_exchange_n(&s_stock_write_lock, 1u, __ATOMIC_ACQUIRE)) {
        hb_trace_log("AVSTKERR", 4u, 0);
        return;
    }
    __atomic_add_fetch(&s_stock_version, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&s_stock_peer0, bytes_word(peer), __ATOMIC_RELAXED);
    __atomic_store_n(&s_stock_peer1, (uint32_t)peer[4] | ((uint32_t)peer[5] << 8),
                     __ATOMIC_RELAXED);
    __atomic_store_n(&s_stock_cid, cid, __ATOMIC_RELAXED);
    __atomic_store_n(&s_stock_volume, frame[10], __ATOMIC_RELAXED);
    __atomic_store_n(&s_stock_received_ms, hb_time_uptime_ms(), __ATOMIC_RELAXED);
    __atomic_store_n(&s_stock_event_generation, generation, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_stock_version, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_stock_write_lock, 0u, __ATOMIC_RELEASE);
}

int stock_volume_sync_allow_route(uint32_t route)
{
    uint32_t task = __atomic_load_n(&s_stock_apply_task, __ATOMIC_ACQUIRE);
    if (!task || task != btlog_avrcp_current_task()) {
        if (route == BT_AUDIO_ROUTE && __atomic_load_n(&s_stock_active, __ATOMIC_ACQUIRE))
            __atomic_add_fetch(&s_stock_generation, 1u, __ATOMIC_RELEASE);
        return 1;
    }
    if (route == BT_AUDIO_ROUTE)
        return 1;
    __atomic_store_n(&s_stock_rejected_route, route, __ATOMIC_RELEASE);
    return 0;
}

/* Sets the iPod's volume to what the AirPods have, without sending it back to them. */
static int apply_from_airpods(void *manager, uint32_t target, uint32_t task)
{
    void *const *vtable = *(void *const *const *)manager;
    __atomic_store_n(&s_stock_rejected_route, 0xffffffffu, __ATOMIC_RELAXED);
    __atomic_store_n(&s_stock_apply_task, task, __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_remote_apply_depth, 1u, __ATOMIC_ACQ_REL);
    ((volmgr_set_fn)vtable[0x74u / 4u])(manager, target, 1u);
    __atomic_sub_fetch(&s_remote_apply_depth, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_stock_apply_task, 0u, __ATOMIC_RELEASE);
    return __atomic_load_n(&s_stock_rejected_route, __ATOMIC_ACQUIRE) == 0xffffffffu &&
           volume_current(manager) == target;
}

void stock_volume_sync_poll(void)
{
    hb_aap_auto_poll();
    hb_aap_handoff_wake();
    half_connect_poll();
    limit_poll();
    if (!__atomic_load_n(&s_stock_active, __ATOMIC_ACQUIRE)) return;
    uint32_t version = __atomic_load_n(&s_stock_version, __ATOMIC_ACQUIRE);
    if (!version || (version & 1u) || version == s_stock_consumed) return;
    uint32_t peer0 = __atomic_load_n(&s_stock_peer0, __ATOMIC_RELAXED);
    uint32_t peer1 = __atomic_load_n(&s_stock_peer1, __ATOMIC_RELAXED);
    uint32_t recorded_cid = __atomic_load_n(&s_stock_cid, __ATOMIC_RELAXED);
    uint32_t volume = __atomic_load_n(&s_stock_volume, __ATOMIC_RELAXED);
    uint32_t received = __atomic_load_n(&s_stock_received_ms, __ATOMIC_RELAXED);
    uint32_t generation = __atomic_load_n(&s_stock_event_generation, __ATOMIC_RELAXED);
    if (version != __atomic_load_n(&s_stock_version, __ATOMIC_ACQUIRE)) return;
    uint32_t age = hb_time_uptime_ms() - received;
    if (age > 2000u) {
        s_stock_consumed = version;
        hb_trace_log("AVSTKERR", 5u, age);
        return;
    }
    uint8_t peer[6];
    unsigned cid;
    if (!hb_aap_avrcp_find_peer(&cid, peer) || cid != recorded_cid ||
        bytes_word(peer) != peer0 || ((uint32_t)peer[4] | ((uint32_t)peer[5] << 8)) != peer1) {
        s_stock_consumed = version;
        hb_trace_log("AVSTKERR", 6u, 0);
        return;
    }
    if (age < 50u) return;
    s_stock_consumed = version;
    __atomic_store_n(&s_last_sent_valid, 0u, __ATOMIC_RELEASE);
    void *manager = volume_manager();
    uint32_t limit = manager ? volume_limit(manager) : 0;
    uint32_t task = btlog_avrcp_current_task();
    if (!limit || !task) {
        hb_trace_log("AVSTKERR", 7u, 0);
        return;
    }
    uint32_t target = avrcp_volume_native_limited((uint8_t)volume, limit);
    if (volume > avrcp_volume_cap(limit)) __atomic_store_n(&s_over_limit, 1u, __ATOMIC_RELEASE);
    if (volume_current(manager) == target) return;
    if (version != __atomic_load_n(&s_stock_version, __ATOMIC_ACQUIRE)) return;
    if (generation != __atomic_load_n(&s_stock_generation, __ATOMIC_ACQUIRE)) {
        hb_trace_log("AVSTKERR", 9u, 0);
        return;
    }
    if (!apply_from_airpods(manager, target, task)) {
        hb_trace_log("AVSTKERR", 8u, volume_current(manager));
        return;
    }
    hb_trace_log("AVSTKVOL", (volume << 24) | target, age);
}

static void schedule_send(void);
static void schedule_register(void);
static void schedule_capabilities(void);
static void queue_dispatch(void);

static uint32_t notification_state(const uint8_t peer[6])
{
    uint32_t state = __atomic_load_n(&s_notification_state, __ATOMIC_ACQUIRE);
    uint32_t peer0 = bytes_word(peer);
    uint32_t peer1 = (uint32_t)peer[4] | ((uint32_t)peer[5] << 8);
    if (!state ||
        __atomic_load_n(&s_notification_peer0, __ATOMIC_RELAXED) != peer0 ||
        __atomic_load_n(&s_notification_peer1, __ATOMIC_RELAXED) != peer1)
        return 0;
    if (state == 1u &&
        (uint32_t)(hb_time_uptime_ms() -
                   __atomic_load_n(&s_notification_since_ms, __ATOMIC_RELAXED)) > 3000u) {
        uint32_t expected = 1u;
        __atomic_compare_exchange_n(&s_notification_state, &expected, 0u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        return 0;
    }
    if (state == 3u &&
        (uint32_t)(hb_time_uptime_ms() -
                   __atomic_load_n(&s_notification_since_ms, __ATOMIC_RELAXED)) > 1000u) {
        uint32_t expected = 3u;
        __atomic_compare_exchange_n(&s_notification_state, &expected, 0u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        return 0;
    }
    return state;
}

static void notification_state_set(const uint8_t peer[6], uint32_t state)
{
    __atomic_store_n(&s_notification_peer0, bytes_word(peer), __ATOMIC_RELAXED);
    __atomic_store_n(&s_notification_peer1,
                     (uint32_t)peer[4] | ((uint32_t)peer[5] << 8), __ATOMIC_RELAXED);
    __atomic_store_n(&s_notification_since_ms, hb_time_uptime_ms(), __ATOMIC_RELAXED);
    __atomic_store_n(&s_notification_state, state, __ATOMIC_RELEASE);
}

static uint32_t capability_state(const uint8_t peer[6])
{
    uint32_t state = __atomic_load_n(&s_capability_state, __ATOMIC_ACQUIRE);
    uint32_t peer0 = bytes_word(peer);
    uint32_t peer1 = (uint32_t)peer[4] | ((uint32_t)peer[5] << 8);
    if (!state ||
        __atomic_load_n(&s_capability_peer0, __ATOMIC_RELAXED) != peer0 ||
        __atomic_load_n(&s_capability_peer1, __ATOMIC_RELAXED) != peer1)
        return 0;
    uint32_t timeout = state == 1u ? 3000u : state == 4u ? 1000u : 0u;
    if (timeout &&
        (uint32_t)(hb_time_uptime_ms() -
                   __atomic_load_n(&s_capability_since_ms, __ATOMIC_RELAXED)) > timeout) {
        uint32_t expected = state;
        __atomic_compare_exchange_n(&s_capability_state, &expected, 0u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        return 0;
    }
    return state;
}

static void capability_state_set(const uint8_t peer[6], uint32_t state)
{
    __atomic_store_n(&s_capability_peer0, bytes_word(peer), __ATOMIC_RELAXED);
    __atomic_store_n(&s_capability_peer1,
                     (uint32_t)peer[4] | ((uint32_t)peer[5] << 8), __ATOMIC_RELAXED);
    __atomic_store_n(&s_capability_since_ms, hb_time_uptime_ms(), __ATOMIC_RELAXED);
    __atomic_store_n(&s_capability_state, state, __ATOMIC_RELEASE);
}

__attribute__((section(".text.hook"), used, noinline))
static int volume_set_hook(void *manager, uint32_t route, uint32_t volume,
                           uint32_t a3, uint32_t a4, uint32_t a5)
{
    vol_set_fn original = (vol_set_fn)((uintptr_t)s_vol_set_tramp | 1u);
    if (__atomic_load_n(&s_remote_apply_depth, __ATOMIC_ACQUIRE) && route != BT_AUDIO_ROUTE) {
        __atomic_store_n(&s_remote_route, route, __ATOMIC_RELEASE);
        return -1;
    }

    int result = original(manager, route, stock_volume_sync_limit(manager, route, volume), a3, a4, a5);
    aap_volume_sync_local_set(manager, route);
    return result;
}

static void send_callback(void *arg)
{
    (void)arg;
    uint32_t dispatched_ms = hb_time_uptime_ms();
    uint32_t requested_ms = __atomic_load_n(&s_request_ms, __ATOMIC_ACQUIRE);
    hb_trace_log("AVSYNCQD", dispatched_ms - requested_ms, btlog_avrcp_current_task());
    uint32_t processed = 0;
    int deferred_dispatch = 0;

    for (unsigned tries = 0; tries < 4u; tries++) {
        uint32_t seq = __atomic_load_n(&s_request_seq, __ATOMIC_ACQUIRE);
        uint32_t flags = __atomic_exchange_n(&s_request_flags, 0u, __ATOMIC_ACQ_REL);
        if (seq == processed && !flags) break;
        if (!flags) {
            processed = seq;
            continue;
        }
        uint32_t cid;
        uint8_t peer[6], matched_peer[6];
        uint32_t peer_error = 0u;
        if (!peer_load(&cid, peer)) {
            peer_error = 1u;
        } else if (__atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE)) {
            unsigned found_cid;
            if (!hb_aap_avrcp_find_peer(&found_cid, matched_peer))
                peer_error = 2u;
            else if (cid != (uint32_t)found_cid) {
                peer_error = 3u;
                hb_trace_log("AVCIDMIS", cid, found_cid);
            } else if (memcmp(peer, matched_peer, sizeof peer)) {
                peer_error = 3u;
                hb_trace_log("AVPEERM", cid, seq);
            }
        } else if (!hb_aap_avrcp_test_peer(cid, matched_peer)) {
            peer_error = 2u;
        } else if (memcmp(peer, matched_peer, sizeof peer)) {
            peer_error = 3u;
        }
        if (peer_error) {
            hb_trace_log("AVSYNCER", peer_error, seq);
            if ((flags & VOLUME_REQUEST_SET) &&
                __atomic_load_n(&s_request_volume, __ATOMIC_RELAXED) == VOLUME_HALF_REQUEST)
                __atomic_store_n(&s_half_connect_state, HALF_DONE, __ATOMIC_RELEASE);
            if (flags & VOLUME_REQUEST_REGISTER)
                __atomic_store_n(&s_notification_pending, 0u, __ATOMIC_RELEASE);
            if (flags & VOLUME_REQUEST_CAPABILITIES)
                __atomic_store_n(&s_capability_pending, 0u, __ATOMIC_RELEASE);
            processed = seq;
            continue;
        }
        uint32_t expected_task = __atomic_load_n(&s_bluetooth_task, __ATOMIC_ACQUIRE);
        uint32_t current_task = btlog_avrcp_current_task();
        /* Outbound mode sends from the dispatcher task: the firmware does not run it on the
         * receive task reliably, so it accepts a possible transaction-label race. */
        if (!__atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE) &&
            !avrcp_volume_sender_task_matches(expected_task, current_task) &&
            (flags & (VOLUME_REQUEST_SET | VOLUME_REQUEST_REGISTER |
                      VOLUME_REQUEST_CAPABILITIES))) {
            hb_trace_log("AVSYNTK", expected_task, current_task);
            if (flags & VOLUME_REQUEST_REGISTER)
                __atomic_store_n(&s_notification_pending, 0u, __ATOMIC_RELEASE);
            if (flags & VOLUME_REQUEST_CAPABILITIES)
                __atomic_store_n(&s_capability_pending, 0u, __ATOMIC_RELEASE);
            processed = seq;
            continue;
        }

        uint32_t peer0 = bytes_word(peer);
        uint32_t peer1 = (uint32_t)peer[4] | ((uint32_t)peer[5] << 8);
        if (flags & VOLUME_REQUEST_CAPABILITIES) {
            uint32_t rc = btlog_avrcp_get_capabilities(peer);
            hb_trace_log("AVSYNCGC", rc, cid);
            if (!rc) {
                if (!capability_state(peer)) capability_state_set(peer, 1u);
            } else {
                capability_state_set(peer, 4u);
            }
            __atomic_store_n(&s_capability_pending, 0u, __ATOMIC_RELEASE);
        }
        if (flags & VOLUME_REQUEST_SET) {
            uint32_t volume = __atomic_load_n(&s_request_volume, __ATOMIC_RELAXED);
            if (volume == VOLUME_HALF_REQUEST &&
                __atomic_load_n(&s_half_connect_state, __ATOMIC_ACQUIRE) != HALF_PENDING) {
                void *current_manager = volume_manager();
                if (!current_manager) {
                    hb_trace_log("AVSYNCER", 2u, seq);
                    processed = seq;
                    continue;
                }
                volume = volume_current(current_manager);
            }
            if (volume == VOLUME_HALF_REQUEST &&
                (!hb_aap_avrcp_test_peer(cid, matched_peer) ||
                 memcmp(peer, matched_peer, sizeof peer))) {
                __atomic_store_n(&s_half_connect_state, HALF_DONE, __ATOMIC_RELEASE);
                hb_trace_log("AVHALFER", 5u, cid);
                processed = seq;
                continue;
            }
            if (volume == VOLUME_HALF_REQUEST &&
                (uint32_t)(hb_time_uptime_ms() -
                    __atomic_load_n(&s_request_ms, __ATOMIC_ACQUIRE)) > 2000u) {
                __atomic_store_n(&s_half_connect_state, HALF_DONE, __ATOMIC_RELEASE);
                hb_trace_log("AVHALFER", 4u, cid);
                processed = seq;
                continue;
            }
            void *manager = volume_manager();
            uint32_t limit = manager ? volume_limit(manager) : 0;
            if (!limit) {
                hb_trace_log("AVSYNCER", 2u, seq);
            } else {
                uint8_t absolute = volume == VOLUME_HALF_REQUEST ?
                    (avrcp_volume_cap(limit) < 64u ? avrcp_volume_cap(limit) : 64u) :
                    avrcp_volume_limited(volume, limit);
                int already_sent = volume != VOLUME_HALF_REQUEST &&
                    __atomic_load_n(&s_last_sent_valid, __ATOMIC_ACQUIRE) &&
                    __atomic_load_n(&s_last_sent_peer0, __ATOMIC_RELAXED) == peer0 &&
                    __atomic_load_n(&s_last_sent_peer1, __ATOMIC_RELAXED) == peer1 &&
                    __atomic_load_n(&s_last_sent_volume, __ATOMIC_RELAXED) == absolute;
                if (!already_sent) {
                    uint32_t outbound = __atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE);
                    if (outbound) {
                        uint32_t expected = 0u;
                        if (!__atomic_compare_exchange_n(&s_set_inflight, &expected, 2u, 0,
                                                         __ATOMIC_ACQ_REL,
                                                         __ATOMIC_RELAXED)) {
                            /* A response can beat the label being recorded on another task. */
                            int stale = expected == 1u &&
                                (uint32_t)(hb_time_uptime_ms() -
                                    __atomic_load_n(&s_set_inflight_ms, __ATOMIC_RELAXED)) >
                                    2000u &&
                                __atomic_compare_exchange_n(&s_set_inflight, &expected, 2u, 0,
                                                            __ATOMIC_ACQ_REL,
                                                            __ATOMIC_RELAXED);
                            if (!stale) {
                                __atomic_fetch_or(&s_request_flags, VOLUME_REQUEST_SET,
                                                  __ATOMIC_RELEASE);
                                deferred_dispatch = 1;
                                processed = seq;
                                break;
                            }
                            __atomic_store_n(&s_half_connect_inflight, 0u, __ATOMIC_RELAXED);
                            hb_trace_log("AVSYNCTO", cid, 0);
                        }
                    }
                    uint8_t label = 0xffu;
                    uint32_t rc =
                        btlog_avrcp_set_absolute_volume_with_label(peer, absolute, &label);
                    hb_trace_log("AVSYNCOT", (absolute << 24) | (rc & 0x00ffffffu), cid);
                    if (!rc) {
                        __atomic_store_n(&s_last_sent_peer0, peer0, __ATOMIC_RELAXED);
                        __atomic_store_n(&s_last_sent_peer1, peer1, __ATOMIC_RELAXED);
                        __atomic_store_n(&s_last_sent_volume, absolute, __ATOMIC_RELAXED);
                        __atomic_store_n(&s_last_sent_valid, 1u, __ATOMIC_RELEASE);
                        if (outbound) {
                            __atomic_store_n(&s_set_inflight_cid, cid, __ATOMIC_RELAXED);
                            __atomic_store_n(&s_set_inflight_label, label, __ATOMIC_RELAXED);
                            __atomic_store_n(&s_set_inflight_volume, absolute, __ATOMIC_RELAXED);
                            __atomic_store_n(&s_half_connect_inflight,
                                             volume == VOLUME_HALF_REQUEST, __ATOMIC_RELAXED);
                            __atomic_store_n(&s_set_inflight_ms, hb_time_uptime_ms(),
                                             __ATOMIC_RELAXED);
                            __atomic_store_n(&s_set_inflight, 1u, __ATOMIC_RELEASE);
                            if (label > 0x0fu)
                                hb_trace_log("AVSYNCER", 14u, label);
                        }
                    } else if (outbound) {
                        __atomic_store_n(&s_set_inflight, 0u, __ATOMIC_RELEASE);
                        if (volume == VOLUME_HALF_REQUEST)
                            __atomic_store_n(&s_half_connect_state, HALF_DONE, __ATOMIC_RELEASE);
                    }
                }
            }
        }

        if (!__atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE)) {
            uint32_t capabilities = capability_state(peer);
            if (capabilities == 0u) {
                schedule_capabilities();
            } else if (capabilities == 2u) {
                uint32_t state = notification_state(peer);
                int should_register = (flags & VOLUME_REQUEST_REGISTER) || !state;
                if (should_register && !state) {
                    uint32_t claimed = (flags & VOLUME_REQUEST_REGISTER) ? 1u : 0u;
                    if (!claimed) {
                        uint32_t expected = 0u;
                        claimed = __atomic_compare_exchange_n(&s_notification_pending, &expected,
                                                               1u, 0, __ATOMIC_ACQ_REL,
                                                               __ATOMIC_RELAXED);
                    }
                    if (claimed) {
                        uint32_t rc = btlog_avrcp_register_volume_notification(peer);
                        hb_trace_log("AVSYNCRE", rc, cid);
                        if (!rc) notification_state_set(peer, 1u);
                        else notification_state_set(peer, 3u);
                        __atomic_store_n(&s_notification_pending, 0u, __ATOMIC_RELEASE);
                    }
                }
            } else if (capabilities == 3u && (flags & VOLUME_REQUEST_REGISTER)) {
                hb_trace_log("AVSYNCER", 11u, cid);
            }
        }
        if (flags & VOLUME_REQUEST_REGISTER)
            __atomic_store_n(&s_notification_pending, 0u, __ATOMIC_RELEASE);
        processed = seq;
    }

    __atomic_store_n(&s_dispatch_pending, 0u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&s_request_seq, __ATOMIC_ACQUIRE) != processed ||
        __atomic_load_n(&s_request_flags, __ATOMIC_ACQUIRE)) {
        if (!deferred_dispatch)
            queue_dispatch();
    }
}

static void queue_dispatch(void)
{
    if (__atomic_exchange_n(&s_dispatch_pending, 1u, __ATOMIC_ACQ_REL)) return;
    uint32_t rc = ((dispatch_fn)(AVRCP_DISPATCH_FN | 1u))(send_callback, 0, 0);
    if (rc) {
        __atomic_store_n(&s_dispatch_pending, 0u, __ATOMIC_RELEASE);
        if (__atomic_load_n(&s_request_flags, __ATOMIC_ACQUIRE) & VOLUME_REQUEST_REGISTER)
            __atomic_store_n(&s_notification_pending, 0u, __ATOMIC_RELEASE);
        if (__atomic_load_n(&s_request_flags, __ATOMIC_ACQUIRE) & VOLUME_REQUEST_CAPABILITIES)
            __atomic_store_n(&s_capability_pending, 0u, __ATOMIC_RELEASE);
        hb_trace_log("AVSYNCER", 4u, rc);
    }
}

/* The firmware's dispatch queue only marks work as waiting and does not wake its task, so a queued
 * volume change can sit for seconds. Outbound mode sends from the caller's task instead. */
static void send_volume_request(void)
{
    if (!__atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE)) {
        queue_dispatch();
        return;
    }
    if (!__atomic_exchange_n(&s_dispatch_pending, 1u, __ATOMIC_ACQ_REL))
        send_callback(0);
}

static void schedule_volume(uint32_t volume)
{
    __atomic_store_n(&s_request_volume, volume, __ATOMIC_RELAXED);
    __atomic_store_n(&s_request_ms, hb_time_uptime_ms(), __ATOMIC_RELAXED);
    __atomic_fetch_or(&s_request_flags, VOLUME_REQUEST_SET, __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_request_seq, 1u, __ATOMIC_RELEASE);
    send_volume_request();
}

static void schedule_send(void)
{
    void *manager = volume_manager();
    if (!manager) {
        hb_trace_log("AVSYNCER", 3u, 0);
        return;
    }
    if (__atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&s_peer_valid, __ATOMIC_ACQUIRE)) {
        unsigned cid;
        uint8_t peer[6];
        if (!hb_aap_avrcp_find_peer(&cid, peer)) {
            hb_trace_log("AVSYNCER", 1u, 0);
            return;
        }
        if (!peer_store(cid, peer)) return;
    }
    schedule_volume(volume_current(manager));
}

static void half_connect_poll(void)
{
    uint32_t state = __atomic_load_n(&s_half_connect_state, __ATOMIC_ACQUIRE);
    if (state != HALF_WAIT_PEER && state != HALF_READY && state != HALF_ACCEPTED) return;
    uint32_t cid;
    uint8_t peer[6], matched[6];
    unsigned audio_cid;
    if (!peer_load(&cid, peer) ||
        !hb_aap_avrcp_find_peer(&audio_cid, matched) || cid != audio_cid ||
        memcmp(peer, matched, sizeof peer))
        return;
    uint32_t generation = __atomic_load_n(&s_half_connect_generation, __ATOMIC_ACQUIRE);
    if (generation != __atomic_load_n(&s_local_generation, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s_half_connect_state, HALF_DONE, __ATOMIC_RELEASE);
        hb_trace_log("AVHALFER", 1u, 0);
        return;
    }
    /* The AAP channel can open after the last UI dispatch, so promote from this task too. */
    if (state == HALF_WAIT_PEER) {
        uint32_t expected = HALF_WAIT_PEER;
        if (__atomic_compare_exchange_n(&s_half_connect_state, &expected, HALF_READY, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            hb_trace_log("AVHALFRD", cid, 0);
        return;
    }
    if (state == HALF_READY) {
        uint32_t expected = HALF_READY;
        if (__atomic_compare_exchange_n(&s_half_connect_state, &expected, HALF_PENDING, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            schedule_volume(VOLUME_HALF_REQUEST);
            hb_trace_log("AVHALFQ", cid, 0);
        }
        return;
    }
    void *manager = volume_manager();
    uint32_t limit = manager ? volume_limit(manager) : 0;
    uint32_t task = btlog_avrcp_current_task();
    if (!limit || !task) return;
    uint32_t expected = HALF_ACCEPTED;
    if (!__atomic_compare_exchange_n(&s_half_connect_state, &expected, HALF_DONE, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return;
    uint32_t target = avrcp_volume_native_limited(64u, limit);
    if (volume_current(manager) != target) {
        if (!apply_from_airpods(manager, target, task)) {
            hb_trace_log("AVHALFER", 2u, volume_current(manager));
            return;
        }
    }
    hb_trace_log("AVHALF", target, limit);
}

/* Brings the AirPods back under the volume limit: after the stem or another device turned them up, when
 * they connect louder than allowed, and when the limit is lowered. Only while this iPod plays through them:
 * another device's volume is not ours to change. */
static void limit_poll(void)
{
    uint32_t now = hb_time_uptime_ms();
    uint32_t over = __atomic_load_n(&s_over_limit, __ATOMIC_ACQUIRE);
    if (!over && now - s_limit_ms < LIMIT_CHECK_MS) return;
    s_limit_ms = now;
    void *manager = volume_manager();
    if (!manager || !airpods_output(manager)) return;
    uint32_t limit = volume_limit(manager);
    if (!limit) return;
    /* The firmware forgets the limit when audio moves to Bluetooth; Settings shows this copy. */
    if (VOLMGR_LIMIT(manager) > limit) VOLMGR_LIMIT(manager) = limit;
    if (!hb_aap_playing_here()) return;
    uint32_t first = __atomic_exchange_n(&s_first_volume, 0u, __ATOMIC_ACQ_REL);
    uint32_t task = btlog_avrcp_current_task();
    if (first && (first & 0x7fu) > avrcp_volume_cap(limit)) over = 1u;
    else if (first && !over && task && __atomic_load_n(&s_stock_active, __ATOMIC_ACQUIRE) &&
             __atomic_load_n(&s_active, __ATOMIC_ACQUIRE) &&
             !__atomic_load_n(&s_half_connect_enabled, __ATOMIC_ACQUIRE)) {
        /* Another device may have changed the volume since: show what the AirPods really have. Values that
         * agree on the AirPods' coarser scale are left alone. */
        uint32_t target = avrcp_volume_native_limited((uint8_t)(first & 0x7fu), limit);
        if (avrcp_volume_limited(volume_current(manager), limit) != (first & 0x7fu)) {
            hb_trace_log("AVFIRST", (first << 24) | target, volume_current(manager));
            apply_from_airpods(manager, target, task);
        }
    }
    if (volume_current(manager) > limit) over = 1u;
    if (!over) return;
    __atomic_store_n(&s_over_limit, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_last_sent_valid, 0u, __ATOMIC_RELEASE);
    hb_trace_log("AVLIMIT", volume_current(manager), limit);
    if (volume_current(manager) > limit) {      /* the volume hook passes it on to the AirPods */
        void *const *vtable = *(void *const *const *)manager;
        ((volmgr_set_fn)vtable[0x74u / 4u])(manager, limit, 1u);
    } else if (__atomic_load_n(&s_active, __ATOMIC_ACQUIRE)) {
        schedule_send();
    }
}

/* The highest volume the hook may let through. Everything that sets the volume ends up there. */
uint32_t stock_volume_sync_limit(void *manager, uint32_t route, uint32_t volume)
{
    unsigned cid;
    uint8_t peer[6];
    if (route != BT_AUDIO_ROUTE || !manager || manager != volume_manager() ||
        !hb_aap_avrcp_find_peer(&cid, peer))
        return volume;
    uint32_t limit = volume_limit(manager);
    return limit && volume > limit ? limit : volume;
}

static void schedule_register(void)
{
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&s_notification_pending, &expected, 1u, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return;
    __atomic_store_n(&s_request_ms, hb_time_uptime_ms(), __ATOMIC_RELAXED);
    __atomic_fetch_or(&s_request_flags, VOLUME_REQUEST_REGISTER, __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_request_seq, 1u, __ATOMIC_RELEASE);
    queue_dispatch();
}

static void schedule_capabilities(void)
{
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&s_capability_pending, &expected, 1u, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return;
    __atomic_store_n(&s_request_ms, hb_time_uptime_ms(), __ATOMIC_RELAXED);
    __atomic_fetch_or(&s_request_flags, VOLUME_REQUEST_CAPABILITIES, __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_request_seq, 1u, __ATOMIC_RELEASE);
    queue_dispatch();
}

int aap_volume_sync_init(int earpods_volume_hooked)
{
    if (__atomic_load_n(&s_active, __ATOMIC_ACQUIRE)) return 1;
    if (hb_fs_exists(STOCK_VOLUME_SYNC_OFF_PATH)) return 0;
    int outbound = hb_fs_exists(OUTBOUND_VOLUME_SYNC_PATH);
    int legacy = hb_fs_exists(AVRCP_VOLUME_SYNC_PATH);
    if (!outbound && !legacy) return 0;
    if (outbound) {
        __atomic_store_n(&s_outbound_only, 1u, __ATOMIC_RELEASE);
        if (!btlog_avrcp_sender_ready()) {
            hb_trace_log("AVSYNCER", 12u, 0);
            return 0;
        }
        if (!btlog_avrcp_ready()) {
            hb_trace_log("AVSYNCER", 13u, 0);
            return 0;
        }
        if (hb_fs_exists(HALF_CONNECT_PATH)) {
            if (!earpods_volume_hooked) {
                hb_trace_log("AVHALFER", 3u, 0);
            } else {
                __atomic_store_n(&s_half_connect_enabled, 1u, __ATOMIC_RELEASE);
                hb_trace_log("AVHALFON", 1u, 0);
            }
        }
    } else if (!btlog_avrcp_ready()) {
        hb_trace_log("AVSYNCER", 5u, 0);
        return 0;
    }
    if (earpods_volume_hooked) {
        __atomic_store_n(&s_active, 1u, __ATOMIC_RELEASE);
        hb_trace_log("AVSYNCER", 2u, 0);
        return 1;
    }
    if (memcmp((const void *)VOL_SET, s_vol_set_stock, sizeof s_vol_set_stock)) {
        hb_trace_log("AVSYNCER", 6u, *(volatile uint32_t *)VOL_SET);
        return 0;
    }
    if (!hb_silver_patch_function_abs_stock(VOL_SET, (void *)&volume_set_hook,
                                             s_vol_set_tramp, s_vol_set_stock,
                                             sizeof s_vol_set_stock)) {
        hb_trace_log("AVSYNCER", 7u, 0);
        return 0;
    }
    __atomic_store_n(&s_active, 1u, __ATOMIC_RELEASE);
    hb_trace_log("AVSYNCER", 1u, 0);
    return 1;
}

void aap_volume_sync_local_set(void *manager, uint32_t route)
{
    if (!__atomic_load_n(&s_active, __ATOMIC_ACQUIRE) ||
        !avrcp_volume_should_propagate(
            __atomic_load_n(&s_remote_apply_depth, __ATOMIC_ACQUIRE), route,
            __atomic_load_n(&s_stock_apply_task, __ATOMIC_ACQUIRE),
            btlog_avrcp_current_task()) ||
        !manager || manager != volume_manager())
        return;
    __atomic_add_fetch(&s_local_generation, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_first_volume, 0u, __ATOMIC_RELEASE);        /* the iPod's own volume is newer */
    uint32_t half_state = __atomic_load_n(&s_half_connect_state, __ATOMIC_ACQUIRE);
    if (half_state != HALF_IDLE && half_state != HALF_DONE) {
        __atomic_store_n(&s_half_connect_state, HALF_DONE, __ATOMIC_RELEASE);
        hb_trace_log("AVHALFER", 1u, half_state);
    }
    schedule_send();
}

void aap_volume_sync_peer_connected(unsigned cid, const uint8_t peer[6])
{
    uint8_t matched_peer[6];
    if (!peer || !cid || !__atomic_load_n(&s_active, __ATOMIC_ACQUIRE) ||
        !hb_aap_avrcp_test_peer(cid, matched_peer) ||
        memcmp(peer, matched_peer, sizeof matched_peer))
        return;
    uint32_t previous_cid;
    uint8_t previous_peer[6];
    int had_peer = peer_load(&previous_cid, previous_peer);
    if (!had_peer && __atomic_load_n(&s_peer_valid, __ATOMIC_ACQUIRE)) {
        hb_trace_log("AVPEERBS", cid, 0);
        return;
    }
    int same_peer = had_peer && previous_cid == cid &&
                    !memcmp(previous_peer, peer, sizeof previous_peer);
    if (!peer_store(cid, peer)) return;
    if (!same_peer) {
        __atomic_store_n(&s_last_sent_valid, 0u, __ATOMIC_RELEASE);
        if (__atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE) && had_peer) {
            __atomic_store_n(&s_set_inflight, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_half_connect_inflight, 0u, __ATOMIC_RELEASE);
            __atomic_fetch_and(&s_request_flags, ~VOLUME_REQUEST_SET, __ATOMIC_ACQ_REL);
        }
    }
    uint32_t peer0 = bytes_word(peer);
    uint32_t peer1 = (uint32_t)peer[4] | ((uint32_t)peer[5] << 8);
    uint32_t half_state = __atomic_load_n(&s_half_connect_state, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&s_half_connect_enabled, __ATOMIC_ACQUIRE) &&
        (!half_state ||
         __atomic_load_n(&s_half_connect_cid, __ATOMIC_RELAXED) != cid ||
         __atomic_load_n(&s_half_connect_peer0, __ATOMIC_RELAXED) != peer0 ||
         __atomic_load_n(&s_half_connect_peer1, __ATOMIC_RELAXED) != peer1)) {
        __atomic_store_n(&s_half_connect_cid, cid, __ATOMIC_RELAXED);
        __atomic_store_n(&s_half_connect_peer0, peer0, __ATOMIC_RELAXED);
        __atomic_store_n(&s_half_connect_peer1, peer1, __ATOMIC_RELAXED);
        __atomic_store_n(&s_half_connect_generation,
                         __atomic_load_n(&s_local_generation, __ATOMIC_ACQUIRE),
                         __ATOMIC_RELAXED);
        uint32_t local_pending =
            __atomic_load_n(&s_request_flags, __ATOMIC_ACQUIRE) & VOLUME_REQUEST_SET;
        __atomic_store_n(&s_half_connect_state,
                         (same_peer && half_state == HALF_IDLE) || local_pending ?
                         HALF_DONE : HALF_WAIT_PEER, __ATOMIC_RELEASE);
        hb_trace_log("AVHALFWT", cid,
                     (same_peer && half_state == HALF_IDLE) || local_pending ? 0u : 1u);
    }
    if (__atomic_load_n(&s_set_inflight, __ATOMIC_ACQUIRE) == 1u &&
        __atomic_load_n(&s_set_inflight_cid, __ATOMIC_RELAXED) != cid)
        __atomic_store_n(&s_set_inflight, 0u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&s_half_connect_state, __ATOMIC_ACQUIRE) == HALF_WAIT_PEER &&
            hb_aap_avrcp_test_peer(cid, matched_peer) &&
            !memcmp(peer, matched_peer, sizeof matched_peer)) {
            uint32_t expected = HALF_WAIT_PEER;
            if (__atomic_compare_exchange_n(&s_half_connect_state, &expected, HALF_READY, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                hb_trace_log("AVHALFRD", cid, 0);
        }
        return;
    }
    uint32_t capabilities = capability_state(peer);
    if (!capabilities) schedule_capabilities();
    else if (capabilities == 2u && !notification_state(peer)) schedule_register();
}

void aap_volume_sync_set_response(uint32_t cid,
                                  const avrcp_absolute_volume_response_t *response)
{
    if (!response || !__atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&s_set_inflight, __ATOMIC_ACQUIRE) != 1u ||
        !avrcp_absolute_volume_response_matches(
            __atomic_load_n(&s_set_inflight_cid, __ATOMIC_RELAXED),
            (uint8_t)__atomic_load_n(&s_set_inflight_label, __ATOMIC_RELAXED),
            (uint8_t)__atomic_load_n(&s_set_inflight_volume, __ATOMIC_RELAXED),
            cid, response))
        return;
    uint32_t expected = 1u;
    if (__atomic_compare_exchange_n(&s_set_inflight, &expected, 0u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        if (__atomic_exchange_n(&s_half_connect_inflight, 0u, __ATOMIC_ACQ_REL)) {
            uint32_t half_expected = HALF_PENDING;
            if (__atomic_compare_exchange_n(&s_half_connect_state, &half_expected,
                                            HALF_ACCEPTED, 0, __ATOMIC_ACQ_REL,
                                            __ATOMIC_RELAXED))
                hb_trace_log("AVHALFAC", cid, response->volume);
        }
        hb_trace_log("AVSYNCAR", (response->label << 24) | (response->volume << 16) |
                                  (cid & 0xffffu), cid);
    }
}

void aap_volume_sync_receiver_context(uint32_t receive_task)
{
    if (!receive_task) return;
    __atomic_store_n(&s_bluetooth_task, receive_task, __ATOMIC_RELEASE);
    if (!__atomic_load_n(&s_active, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&s_outbound_only, __ATOMIC_ACQUIRE) ||
        !(__atomic_load_n(&s_request_flags, __ATOMIC_ACQUIRE) & VOLUME_REQUEST_SET))
        return;
    send_volume_request();
}

void aap_volume_sync_peer_disconnected(void)
{
    __atomic_add_fetch(&s_stock_generation, 1u, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&s_peer_epoch, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&s_request_flags, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_bluetooth_task, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_peer_valid, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_half_connect_state, HALF_IDLE, __ATOMIC_RELEASE);
    __atomic_store_n(&s_half_connect_inflight, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_notification_state, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_notification_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_capability_state, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_capability_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_set_inflight, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_last_sent_valid, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_over_limit, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_first_volume, 0u, __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_peer_epoch, 1u, __ATOMIC_RELEASE);
}

void aap_volume_sync_capability_response(unsigned cid, const uint8_t peer[6],
                                         int volume_event_supported)
{
    uint8_t current_peer[6];
    if (!peer || !__atomic_load_n(&s_active, __ATOMIC_ACQUIRE) ||
        !hb_aap_avrcp_test_peer(cid, current_peer) ||
        memcmp(peer, current_peer, sizeof current_peer))
        return;

    if (!peer_store(cid, peer)) return;
    capability_state_set(peer, volume_event_supported ? 2u : 3u);
    hb_trace_log("AVSYNSU", volume_event_supported ? 1u : 0u, cid);
    if (volume_event_supported) schedule_register();
}

void aap_volume_sync_notification(unsigned cid, const uint8_t peer[6],
                                 const avrcp_volume_notification_t *notification,
                                 uint32_t receive_task)
{
    uint8_t current_peer[6];
    if (!peer || !notification ||
        !hb_aap_avrcp_test_peer(cid, current_peer) ||
        memcmp(peer, current_peer, sizeof current_peer))
        return;

    if (!peer_store(cid, peer)) return;
    __atomic_store_n(&s_bluetooth_task, receive_task, __ATOMIC_RELEASE);
    if (!__atomic_load_n(&s_active, __ATOMIC_ACQUIRE) ||
        !hb_aap_avrcp_test_peer(cid, current_peer) ||
        memcmp(peer, current_peer, sizeof current_peer)) return;
    if (!avrcp_volume_is_changed(notification)) {
        notification_state_set(peer, 2u);
        return;
    }
    notification_state_set(peer, 0u);

    void *manager = volume_manager();
    uint32_t limit = manager ? volume_limit(manager) : 0;
    if (!limit) {
        hb_trace_log("AVSYNCER", 8u, notification->volume);
        schedule_register();
        return;
    }
    uint32_t target = avrcp_volume_native_limited(notification->volume, limit);
    uint32_t current = volume_current(manager);
    if (notification->volume > avrcp_volume_cap(limit)) {
        __atomic_store_n(&s_last_sent_valid, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&s_over_limit, 1u, __ATOMIC_RELEASE);
    }
    if (current == target) {
        schedule_register();
        return;
    }

    void *const *vtable = *(void *const *const *)manager;
    volmgr_set_fn setter = (volmgr_set_fn)vtable[0x74u / 4u];
    __atomic_store_n(&s_remote_route, 0xffffffffu, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_remote_apply_depth, 1u, __ATOMIC_ACQ_REL);
    setter(manager, target, 1u);
    __atomic_sub_fetch(&s_remote_apply_depth, 1u, __ATOMIC_RELEASE);

    uint32_t rejected_route = __atomic_load_n(&s_remote_route, __ATOMIC_ACQUIRE);
    uint32_t after = volume_current(manager);
    if (rejected_route != 0xffffffffu || after != target) {
        hb_trace_log("AVSYNCER", 9u,
                     (rejected_route != 0xffffffffu ? rejected_route : after));
        schedule_register();
        return;
    }
    hb_trace_log("AVSYNCIN", (notification->volume << 24) | target, limit);
    schedule_register();
}

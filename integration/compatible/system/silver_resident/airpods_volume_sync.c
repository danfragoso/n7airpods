#include "hb_sdk.h"
#include "hb_silver_uitask.h"
#include "compat_fixes.h"
#include "avrcp_volume.h"
#include "stock_volume_event.h"
#include <string.h>

#define AVRCP_DISPATCH_FN 0x084173dcu
#define VOL_SET           0x081e47a8u
#define VOLMGR_GLOBAL     0x08812ce0u
#define VOLMGR_VTABLE     0x087a04b0u
#define BT_AUDIO_ROUTE    5u
#define AVRCP_VOLUME_LOG_FMT   0x0877cc88u
#define AVRCP_VOLUME_LOG_LR    0x082bc071u
#define AVRCP_VOLUME_LOG_CHANGE 0x082bc20cu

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
static volatile uint32_t s_remote_apply;
static volatile uint32_t s_remote_route;
static volatile uint32_t s_peer_version;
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

enum {
    VOLUME_REQUEST_SET = 1u,
    VOLUME_REQUEST_REGISTER = 2u,
    VOLUME_REQUEST_CAPABILITIES = 4u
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

static void peer_store(uint32_t cid, const uint8_t peer[6])
{
    __atomic_add_fetch(&s_peer_version, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&s_peer_cid, cid, __ATOMIC_RELAXED);
    __atomic_store_n(&s_peer_word0, bytes_word(peer), __ATOMIC_RELAXED);
    __atomic_store_n(&s_peer_word1, (uint32_t)peer[4] | ((uint32_t)peer[5] << 8),
                     __ATOMIC_RELAXED);
    __atomic_store_n(&s_peer_valid, 1u, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_peer_version, 1u, __ATOMIC_RELEASE);
}

static int peer_load(uint32_t *cid, uint8_t peer[6])
{
    for (unsigned tries = 0; tries < 4u; tries++) {
        uint32_t before = __atomic_load_n(&s_peer_version, __ATOMIC_ACQUIRE);
        if (before & 1u) continue;
        uint32_t c = __atomic_load_n(&s_peer_cid, __ATOMIC_RELAXED);
        uint32_t w0 = __atomic_load_n(&s_peer_word0, __ATOMIC_RELAXED);
        uint32_t w1 = __atomic_load_n(&s_peer_word1, __ATOMIC_RELAXED);
        uint32_t valid = __atomic_load_n(&s_peer_valid, __ATOMIC_RELAXED);
        uint32_t after = __atomic_load_n(&s_peer_version, __ATOMIC_ACQUIRE);
        if (before != after || (after & 1u)) continue;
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

static uint32_t volume_maximum(void *manager)
{
    void *const *vtable = *(void *const *const *)manager;
    volmax_fn limited = (volmax_fn)vtable[0x88u / 4u];
    volmax_fn normal = (volmax_fn)vtable[0x84u / 4u];
    uint32_t maximum = limited(manager);
    if (!maximum) maximum = normal(manager);
    if (!maximum || maximum > 0x10000u) return 0;
    return maximum;
}

static uint32_t volume_current(void *manager)
{
    return *(volatile uint32_t *)((uint8_t *)manager + 0x6cu);
}

int stock_volume_sync_init(int earpods_volume_hooked)
{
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
        frame[9] != AVRCP_VOLUME_LOG_CHANGE ||
        frame[12] < 0x08000000u || frame[12] > 0x0c000000u - 18u)
        return;
    /* Sample before looking up the channel. A disconnect or a local change
     * during lookup must also invalidate this event, even if the CID is reused. */
    uint32_t generation = __atomic_load_n(&s_stock_generation, __ATOMIC_ACQUIRE);
    if (!stock_volume_event((const char *)(uintptr_t)frame[9],
                            (const char *)(uintptr_t)frame[12], frame[10], peer) ||
        !hb_aap_avrcp_find_peer(&cid, current_peer) ||
        memcmp(peer, current_peer, sizeof peer))
        return;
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

void stock_volume_sync_poll(void)
{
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
    void *manager = volume_manager();
    uint32_t maximum = manager ? volume_maximum(manager) : 0;
    uint32_t task = btlog_avrcp_current_task();
    if (!maximum || !task) {
        hb_trace_log("AVSTKERR", 7u, 0);
        return;
    }
    uint32_t target = avrcp_volume_to_native((uint8_t)volume, maximum);
    if (volume_current(manager) == target) return;
    if (version != __atomic_load_n(&s_stock_version, __ATOMIC_ACQUIRE)) return;
    if (generation != __atomic_load_n(&s_stock_generation, __ATOMIC_ACQUIRE)) {
        hb_trace_log("AVSTKERR", 9u, 0);
        return;
    }
    void *const *vtable = *(void *const *const *)manager;
    volmgr_set_fn setter = (volmgr_set_fn)vtable[0x74u / 4u];
    __atomic_store_n(&s_stock_rejected_route, 0xffffffffu, __ATOMIC_RELAXED);
    __atomic_store_n(&s_stock_apply_task, task, __ATOMIC_RELEASE);
    setter(manager, target, 1u);
    __atomic_store_n(&s_stock_apply_task, 0u, __ATOMIC_RELEASE);
    uint32_t rejected = __atomic_load_n(&s_stock_rejected_route, __ATOMIC_ACQUIRE);
    uint32_t after = volume_current(manager);
    if (rejected != 0xffffffffu || after != target) {
        hb_trace_log("AVSTKERR", 8u, rejected != 0xffffffffu ? rejected : after);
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
    if (__atomic_load_n(&s_remote_apply, __ATOMIC_ACQUIRE) && route != BT_AUDIO_ROUTE) {
        __atomic_store_n(&s_remote_route, route, __ATOMIC_RELEASE);
        return -1;
    }

    int result = original(manager, route, volume, a3, a4, a5);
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
        } else if (!hb_aap_avrcp_test_peer(cid, matched_peer)) {
            peer_error = 2u;
        } else if (memcmp(peer, matched_peer, sizeof peer)) {
            peer_error = 3u;
        }
        if (peer_error) {
            hb_trace_log("AVSYNCER", peer_error, seq);
            if (flags & VOLUME_REQUEST_REGISTER)
                __atomic_store_n(&s_notification_pending, 0u, __ATOMIC_RELEASE);
            if (flags & VOLUME_REQUEST_CAPABILITIES)
                __atomic_store_n(&s_capability_pending, 0u, __ATOMIC_RELEASE);
            processed = seq;
            continue;
        }
        uint32_t expected_task = __atomic_load_n(&s_bluetooth_task, __ATOMIC_ACQUIRE);
        uint32_t current_task = btlog_avrcp_current_task();
        if (expected_task && current_task != expected_task)
            hb_trace_log("AVSYNTK", expected_task, current_task);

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
            void *manager = volume_manager();
            uint32_t maximum = manager ? volume_maximum(manager) : 0;
            if (!maximum) {
                hb_trace_log("AVSYNCER", 2u, seq);
            } else {
                uint8_t absolute = avrcp_volume_from_native(volume, maximum);
                int already_sent =
                    __atomic_load_n(&s_last_sent_valid, __ATOMIC_ACQUIRE) &&
                    __atomic_load_n(&s_last_sent_peer0, __ATOMIC_RELAXED) == peer0 &&
                    __atomic_load_n(&s_last_sent_peer1, __ATOMIC_RELAXED) == peer1 &&
                    __atomic_load_n(&s_last_sent_volume, __ATOMIC_RELAXED) == absolute;
                if (!already_sent) {
                    uint32_t rc = btlog_avrcp_set_absolute_volume(peer, absolute);
                    hb_trace_log("AVSYNCOT", (absolute << 24) | (rc & 0x00ffffffu), cid);
                    if (!rc) {
                        __atomic_store_n(&s_last_sent_peer0, peer0, __ATOMIC_RELAXED);
                        __atomic_store_n(&s_last_sent_peer1, peer1, __ATOMIC_RELAXED);
                        __atomic_store_n(&s_last_sent_volume, absolute, __ATOMIC_RELAXED);
                        __atomic_store_n(&s_last_sent_valid, 1u, __ATOMIC_RELEASE);
                    }
                }
            }
        }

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
        if (flags & VOLUME_REQUEST_REGISTER)
            __atomic_store_n(&s_notification_pending, 0u, __ATOMIC_RELEASE);
        processed = seq;
    }

    __atomic_store_n(&s_dispatch_pending, 0u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&s_request_seq, __ATOMIC_ACQUIRE) != processed ||
        __atomic_load_n(&s_request_flags, __ATOMIC_ACQUIRE))
        queue_dispatch();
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

static void schedule_send(void)
{
    void *manager = volume_manager();
    if (!manager) {
        hb_trace_log("AVSYNCER", 3u, 0);
        return;
    }
    __atomic_store_n(&s_request_volume, volume_current(manager), __ATOMIC_RELAXED);
    __atomic_store_n(&s_request_ms, hb_time_uptime_ms(), __ATOMIC_RELAXED);
    __atomic_fetch_or(&s_request_flags, VOLUME_REQUEST_SET, __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_request_seq, 1u, __ATOMIC_RELEASE);
    queue_dispatch();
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
    if (hb_fs_exists(STOCK_VOLUME_SYNC_OFF_PATH) || !hb_fs_exists(AVRCP_VOLUME_SYNC_PATH))
        return 0;
    if (!btlog_avrcp_ready()) {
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
            __atomic_load_n(&s_remote_apply, __ATOMIC_ACQUIRE), route) ||
        !manager || manager != volume_manager())
        return;
    schedule_send();
}

void aap_volume_sync_peer_connected(unsigned cid, const uint8_t peer[6])
{
    uint8_t matched_peer[6];
    if (!peer || !cid || !__atomic_load_n(&s_active, __ATOMIC_ACQUIRE) ||
        !hb_aap_avrcp_test_peer(cid, matched_peer) ||
        memcmp(peer, matched_peer, sizeof matched_peer))
        return;
    peer_store(cid, peer);
    uint32_t capabilities = capability_state(peer);
    if (!capabilities) schedule_capabilities();
    else if (capabilities == 2u && !notification_state(peer)) schedule_register();
}

void aap_volume_sync_peer_disconnected(void)
{
    __atomic_add_fetch(&s_stock_generation, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&s_request_flags, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_bluetooth_task, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_peer_valid, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_notification_state, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_notification_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_capability_state, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_capability_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_last_sent_valid, 0u, __ATOMIC_RELEASE);
}

void aap_volume_sync_capability_response(unsigned cid, const uint8_t peer[6],
                                         int volume_event_supported)
{
    uint8_t current_peer[6];
    if (!peer || !__atomic_load_n(&s_active, __ATOMIC_ACQUIRE) ||
        !hb_aap_avrcp_test_peer(cid, current_peer) ||
        memcmp(peer, current_peer, sizeof current_peer))
        return;

    peer_store(cid, peer);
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

    peer_store(cid, peer);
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
    uint32_t maximum = manager ? volume_maximum(manager) : 0;
    if (!maximum) {
        hb_trace_log("AVSYNCER", 8u, notification->volume);
        schedule_register();
        return;
    }
    uint32_t target = avrcp_volume_to_native(notification->volume, maximum);
    uint32_t current = volume_current(manager);
    if (current == target) {
        schedule_register();
        return;
    }

    void *const *vtable = *(void *const *const *)manager;
    volmgr_set_fn setter = (volmgr_set_fn)vtable[0x74u / 4u];
    __atomic_store_n(&s_remote_route, 0xffffffffu, __ATOMIC_RELAXED);
    __atomic_store_n(&s_remote_apply, 1u, __ATOMIC_RELEASE);
    setter(manager, target, 1u);
    __atomic_store_n(&s_remote_apply, 0u, __ATOMIC_RELEASE);

    uint32_t rejected_route = __atomic_load_n(&s_remote_route, __ATOMIC_ACQUIRE);
    uint32_t after = volume_current(manager);
    if (rejected_route != 0xffffffffu || after != target) {
        hb_trace_log("AVSYNCER", 9u,
                     (rejected_route != 0xffffffffu ? rejected_route : after));
        schedule_register();
        return;
    }
    hb_trace_log("AVSYNCIN", (notification->volume << 24) | target, maximum);
    schedule_register();
}

/* aap_transport — the resident owns the AAP L2CAP channel.
 *
 * Why here: FUN_083d8e60 stores the receive callback and its context in the L2CAP
 * control block, and app images are unloaded with their heap arena. Opening from
 * the app returned rc=0 and then killed the device, twice. The same call from the
 * resident's dispatch hook works and keeps working.
 *
 * Safety rules:
 *   - No writes to fixed addresses. All state lives in this file's .bss and is
 *     published through hb_shared with a magic guard.
 *   - One open per link, bounded retries, never from the touch hook.
 *   - Config argument is a >= 0x18-byte zeroed STRUCTURE (the routine reads
 *     +0x06/+0x08/+0x0c and dereferences +0x10); the 8 bytes the stack accepted
 *     from a live AVDTP entry go at the front.
 */
#include "hb_sdk.h"
#include "hb_shared.h"
#include "hb_aap_shared.h"
#include "compat_fixes.h"
#include "avrcp_test.h"
#include "aap_handoff.h"
#include "aap_auto.h"
#include <string.h>
#ifdef AAP_RELAY_DIAGNOSTIC
#include "aap_relay_diag.h"
#endif

/* Every transport breadcrumb also lands on the BT flight recorder's timeline (btlog.c), next to
 * what the stack itself logs, so one readout shows our action and the stack's reaction. */
#define hb_trace_log(t, a, b) do { hb_trace_log((t), (a), (b)); btl_mark((t), (a), (b)); } while (0)

#define STATE_PTR_VAR 0x080f2058u
#define CCB_SIZE      0x88u
#define MAX_CCB       24u
#define AVRCP_PSM     0x0017u
#define AVDTP_PSM     0x0019u
#define AAP_PSM       0x1001u

#define A_L2C_OPEN    0x083d8a61u   /* FUN_083d8e60 */

static hb_aap_state_t s_aap;
static uint8_t s_cfg[24] __attribute__((aligned(8)));
static uint8_t s_bd[6];
static uint8_t s_sinkbuf[1024] __attribute__((aligned(8)));
static int s_ready_published;
static unsigned s_settle;
static int s_bd_valid;
static unsigned s_prev_avdtp = 999u;
static uint32_t s_pending_ms;      /* open issued, channel not yet seen open */
static unsigned s_fail;            /* consecutive failed attempts */
static int s_was_open;             /* an AAP session was open */
static int s_volume_peer_seen;
static unsigned s_volume_peer_cid;
static uint8_t s_volume_peer[6];
static int s_need_new_link;        /* session ended: wait for a new AVDTP link */
static unsigned s_open_avcid;      /* AVDTP cid of the link we last opened on */
static uint32_t s_next_ms;         /* cooldown: earliest time for the next attempt */
static uint32_t s_channel_sig;
static uint32_t s_channel_peer0;
static uint32_t s_channel_peer1;
static int s_channel_snapshot_valid;
static int s_channel_btl_logged;
static uint32_t s_poll_busy;       /* the UI task and an app's draw tick can both drive the poll */
static uint32_t s_poll_ms;         /* uptime of the last completed poll */
static uint32_t s_link_ms;         /* background poll: when the current AVDTP link was first seen */

/* Handoff between devices (aap_handoff.h). Everything here runs on the Bluetooth task: from the sink when a
 * message arrives, or dispatched by hb_aap_handoff_wake. The UI poll sleeps with the screen, so it cannot
 * be the one to notice that play was pressed. */
#define HANDOFF_PATH "/Apps/Data/airpods-handoff.on"
static uint32_t s_ho_on;
static void handoff_receive(const uint8_t *p, unsigned len);
static void auto_load(void);
static void auto_requests(void);
static uint32_t s_ear_opens;       /* the session the ear state in s_aap belongs to */

#ifdef AAP_RELAY_DIAGNOSTIC
#define AAP_DIAG_MARKER "/Apps/Data/aap-relay-diag.once"
#define AAP_DIAG_TASK_PTR 0x0890b950u
static aap_diag_peers_t s_diag_peers;
static uint32_t s_diag_deadline, s_diag_active, s_diag_lock;
static uint32_t s_diag_depth[2], s_diag_task[2], s_diag_samples[2], s_diag_packets, s_diag_warnings;

static int aap_diag_active(void)
{
    if (!__atomic_load_n(&s_diag_active, __ATOMIC_ACQUIRE)) return 0;
    uint32_t now = hb_time_uptime_ms();
    if ((int32_t)(now - s_diag_deadline) < 0) return 1;
    uint32_t expected = 1u;
    if (__atomic_compare_exchange_n(&s_diag_active, &expected, 0u, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        hb_trace_log("AARDEND ", 1u, now);
    return 0;
}

static int aap_diag_enter(unsigned which)
{
    if (!aap_diag_active()) return 0;
    __atomic_fetch_add(&s_diag_depth[which], 1u, __ATOMIC_ACQUIRE);
    uint32_t task = *(volatile uint32_t *)(uintptr_t)AAP_DIAG_TASK_PTR;
    uint32_t other = __atomic_load_n(&s_diag_task[1u - which], __ATOMIC_ACQUIRE);
    __atomic_store_n(&s_diag_task[which], task, __ATOMIC_RELEASE);
    unsigned sample = __atomic_fetch_add(&s_diag_samples[which], 1u, __ATOMIC_RELAXED);
    uint32_t overlap = __atomic_load_n(&s_diag_depth[1u - which], __ATOMIC_ACQUIRE) != 0;
    uint32_t comparison = task && other ? (task == other ? 1u : 2u) : 0u;
    if (sample < 16u) {
        hb_trace_log("AARDCTX ", (which << 8) | overlap, comparison);
    }
    uint32_t warning = (overlap ? 1u : 0u) | (comparison == 2u ? 2u : 0u);
    uint32_t previous = __atomic_fetch_or(&s_diag_warnings, warning, __ATOMIC_RELAXED);
    if (warning & ~previous) hb_trace_log("AARDWARN", warning & ~previous, which);
    return 1;
}

static void aap_diag_leave(unsigned which, int entered)
{
    if (entered) __atomic_fetch_sub(&s_diag_depth[which], 1u, __ATOMIC_RELEASE);
}

static void aap_diag_packet(const uint8_t *p, unsigned len)
{
    if (!aap_diag_active() || len < 6 || (p[4] != 0x2e && p[4] != 0x0e) || p[5] != 0)
        return;
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&s_diag_lock, &expected, 1u, 0,
                                     __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        hb_trace_log("AARDERR ", 2u, 0);
        return;
    }
    if (s_diag_packets == 32u) {
        s_diag_packets++;
        hb_trace_log("AARDEND ", 2u, hb_time_uptime_ms());
    } else if (s_diag_packets < 32u) {
        s_diag_packets++;
        aap_diag_entry_t entries[AAP_DIAG_PEERS];
        int n;
        if (p[4] == 0x2e) {
            n = aap_diag_connected(&s_diag_peers, p, len, entries);
            if (n >= 0) {
                hb_trace_log("AARDLIST", (uint32_t)n, hb_time_uptime_ms());
                for (int i = 0; i < n; i++)
                    hb_trace_log("AARDPEER", ((uint32_t)entries[i].peer << 16) |
                                 ((uint32_t)entries[i].first << 8) | entries[i].second, 0);
            }
        } else {
            n = aap_diag_source(&s_diag_peers, p, len, entries);
            if (n == 0)
                hb_trace_log("AARDSRC ", ((uint32_t)entries[0].peer << 8) |
                             entries[0].first, hb_time_uptime_ms());
        }
        if (n < 0) hb_trace_log("AARDERR ", 3u, p[4]);
    }
    __atomic_store_n(&s_diag_lock, 0u, __ATOMIC_RELEASE);
}
#endif

/* open_rc sentinels for "skipped" states (negative, outside firmware range) */
#define RC_SKIP_NO_AVDTP      (-100)
#define RC_SKIP_A2DP_STREAM   (-101)
#define RC_SKIP_ONE_PER_BOOT  (-102)
#define RC_SKIP_SETTLING      (-103)
#define SETTLE_TICKS          1u

#ifdef AAP_EXTENSION
/* As an add-on (system/airpods_extension) the state is handed out by its service query: the shared block belongs to
 * the resident and may end before these fields. */
hb_aap_state_t *hb_aap_shared_state(void) { return &s_aap; }
static void publish(void) { s_ready_published = 1; }
#else
static void publish(void)
{
    if (!hb_shared) return;
    hb_shared->aap_state = &s_aap;
    __asm__ volatile("dsb sy" : : : "memory");
    hb_shared->aap_magic = HB_AAP_SHARED_MAGIC;
    s_ready_published = 1;
}
#endif

int hb_aap_poll(void);     /* forward decl for the trampoline below */

void hb_aap_init(void)
{
    s_aap.magic = HB_AAP_SHARED_MAGIC;
    s_aap.abi = HB_AAP_SHARED_ABI;
    s_aap.size = sizeof s_aap;
    s_aap.mode_seen = -1;
    s_aap.batt_l = s_aap.batt_r = s_aap.batt_c = -1;
    s_aap.ear_l = s_aap.ear_r = -1;
    s_aap.poll = &hb_aap_poll;
    s_aap.want_open = 1;   /* auto-arm: open as soon as conditions allow */
    for (unsigned i = 0; i < 64u; i++) s_aap.ctl_val[i] = s_aap.ctl_val2[i] = 0xff;
#ifdef AAP_RELAY_DIAGNOSTIC
    if (hb_fs_exists(AAP_DIAG_MARKER)) {
        if (!hb_fs_remove(AAP_DIAG_MARKER)) hb_trace_log("AARDERR ", 1u, 0);
        else {
            s_diag_deadline = hb_time_uptime_ms() + 120000u;
            __atomic_store_n(&s_diag_active, 1u, __ATOMIC_RELEASE);
            hb_trace_log("AARDARM ", 1u, s_diag_deadline);
        }
    }
#endif
    s_ho_on = hb_fs_exists(HANDOFF_PATH) ? 1u : 0u;
    auto_load();
    aap_le_attach(&s_aap); /* BLE side: advertisement parser + scan control (aap_le.c) */
    if (hb_shared) publish();
}

/* Receive sink: cb(cid, data, len, fn). The buffer is shared and reused, so the
 * only safe thing to do is copy what we need now. */
static unsigned s_cb_log;
static uint32_t s_ready_opens;                  /* the session whose channel the firmware reported open */
static void aap_advance(void);

/* The firmware calls this for several event kinds with different argument shapes,
 * so nothing may be dereferenced until it is proven to be a sane RAM pointer. */
__attribute__((used, noinline))
static void *aap_sink(void *a, void *b, void *c, void *d)
{
#ifdef AAP_RELAY_DIAGNOSTIC
    int diag_entered = aap_diag_enter(1u);
#endif
    uint32_t pb = (uint32_t)(uintptr_t)b;
    unsigned len = (unsigned)(uintptr_t)c;
    {   /* one compact line per event: the ring is circular, so the entries right
         * before a reset are what survive. */
        unsigned op = 0xffff;
        if (pb >= 0x08000000u && pb < 0x0c000000u && len >= 6 && len <= 1024u)
            op = (unsigned)((const uint8_t *)b)[4] | ((unsigned)((const uint8_t *)b)[5] << 8);
        ++s_cb_log;
        if (op == 0xffff) {
            hb_trace_log("AAPEV   ", (uint32_t)(uintptr_t)a, pb);
            hb_trace_log("AAPEV2  ", (uint32_t)(uintptr_t)c, (uint32_t)(uintptr_t)d);
        }
        hb_trace_log("AAPRX   ", ((uint32_t)len << 16) | (op & 0xffffu), hb_time_uptime_ms());
    }
    s_ready_opens = s_aap.opens;
    if (pb >= 0x08000000u && pb < 0x0c000000u && len >= 6 && len <= 1024u && s_ear_opens != s_aap.opens) {
        s_aap.ear_l = s_aap.ear_r = -1;             /* a new session: nothing is known about the ears yet */
        s_ear_opens = s_aap.opens;                  /* and the AirPods answered: before aap_advance looks */
    }
    aap_advance();
    if (pb >= 0x08000000u && pb < 0x0c000000u && len >= 6 && len <= 1024u) {
        const uint8_t *p = (const uint8_t *)b;
#ifdef AAP_RELAY_DIAGNOSTIC
        if (len <= 0x0c000000u - pb) aap_diag_packet(p, len);
#endif
        s_aap.rx_count++;
        if (s_ho_on) handoff_receive(p, len);
        unsigned op = (unsigned)p[4] | ((unsigned)p[5] << 8);
        if (op == 0x0004 && len >= 7) {                 /* battery */
            unsigned n = p[6], i = 7;
            for (unsigned k = 0; k < n && i + 4 < len; k++, i += 5) {
                int lvl = (p[i + 3] == 0x04) ? -1 : (int)p[i + 2];   /* 4 = not present */
                hb_trace_log("AAPBAT  ", ((uint32_t)p[i] << 8) | p[i + 3], (uint32_t)lvl);
                /* The whole 5-byte entry, unmapped: does a "disconnected" entry still carry a level? */
                hb_trace_log("AAPBR   ", ((uint32_t)p[i] << 24) | ((uint32_t)p[i + 1] << 16) |
                                         ((uint32_t)p[i + 2] << 8) | p[i + 3], p[i + 4]);
                /* Status 4 = "disconnected" (bud in a closed case / case not seen): keep the last
                 * level we knew instead of blanking it, and publish the status so the app can mark
                 * it as stale. 1 charging, 2 discharging. */
                if (p[i] == 0x04) { s_aap.st_l = p[i + 3]; if (lvl >= 0) s_aap.batt_l = lvl; }
                else if (p[i] == 0x02) { s_aap.st_r = p[i + 3]; if (lvl >= 0) s_aap.batt_r = lvl; }
                else if (p[i] == 0x08) { s_aap.st_c = p[i + 3]; if (lvl >= 0) s_aap.batt_c = lvl; }
            }
        } else if (op == 0x002e || op == 0x0053) {      /* unknown: dump for analysis */
            /* byte-wise: the receive buffer is not word aligned */
            for (unsigned w = 0; w + 8 <= len && w < 40; w += 8) {
                uint32_t x = 0, y = 0;
                for (unsigned k = 0; k < 4; k++) {
                    x |= (uint32_t)p[w + k] << (8 * k);
                    y |= (uint32_t)p[w + 4 + k] << (8 * k);
                }
                hb_trace_log("AAPD    ", x, y);
            }
        } else if (op == 0x0006 && len >= 8) {          /* ear detection */
            s_aap.ear_l = p[6];
            s_aap.ear_r = p[7];
        } else if (op == 0x0009 && len >= 8) {            /* control notification: 09 00 id v1 v2 .. */
            unsigned id = p[6];
            if (id == 0x0d) s_aap.mode_seen = p[7];
            if (id < 64u) {
                uint8_t value2 = len > 8u ? p[8] : 0u;
                uint8_t previous = s_aap.ctl_val[id];
                uint8_t previous2 = s_aap.ctl_val2[id];
                s_aap.ctl_val[id] = p[7];
                s_aap.ctl_val2[id] = value2;
                s_aap.ctl_seq[id]++;
                if (previous != p[7] || previous2 != value2)
                    hb_trace_log("AAPCTLR ", (id << 16) | ((uint32_t)previous << 8) | p[7],
                                 ((uint32_t)previous2 << 8) | value2);
            }
        } else if (op == 0x001d && len > 14u) {          /* device information: NUL-separated strings from p[11] */
            unsigned o = 11u;
            while (o < 16u && o < len && (p[o] < 0x20 || p[o] > 0x7e)) o++;   /* tolerate a shifted start */
            char *dst[5] = { s_aap.dev_name, s_aap.dev_model, 0, s_aap.dev_serial, s_aap.dev_fw };
            unsigned cap[5] = { sizeof s_aap.dev_name, sizeof s_aap.dev_model, 0, sizeof s_aap.dev_serial, sizeof s_aap.dev_fw };
            for (unsigned f = 0; f < 5u && o < len; f++) {
                unsigned k = 0;
                for (; o < len && p[o]; o++) {
                    if (dst[f] && k + 1u < cap[f] && p[o] >= 0x20 && p[o] <= 0x7e) dst[f][k++] = (char)p[o];
                }
                if (dst[f]) dst[f][k] = 0;
                o++;                                     /* skip the NUL */
            }
            hb_trace_log("AAPINFO ", s_aap.dev_model[0], s_aap.dev_name[0]);
        } else if (op == 0x0031 && len >= 12) {          /* proximity keys: count, then {type, ?, len, ?, key} */
            unsigned cnt = p[6], o = 7;
            for (unsigned k = 0; k < cnt && o + 4u <= len; k++) {
                unsigned ty = p[o], kl = p[o + 2];
                o += 4u;
                if (o + kl > len) break;
                if (ty == 0x04 && kl == 16u) { aap_le_set_key(p + o); s_aap.key_state |= 1u; }
                else if (ty == 0x01 && kl == 16u) s_aap.key_state |= 2u;   /* IRK: noted, not stored */
                o += kl;
            }
            /* count and state only, never key bytes */
            hb_trace_log("AAPKEYS ", cnt, s_aap.key_state);
        }
        /* Raw payload (first 12 bytes after the opcode) of every other short message, so the
         * messages that arrive when a bud docks (0x0008, 0x000c, 0x000e) can be decoded offline.
         * Byte-wise: the receive buffer is not word aligned. */
        if (op != 0x0004 && op != 0x002e && op != 0x0053 && op != 0x0031 && op != 0x0030 && len <= 40u) {
            uint32_t w[3] = { 0, 0, 0 };
            for (unsigned k = 0; k < 12u && 6u + k < len; k++)
                w[k >> 2] |= (uint32_t)p[6u + k] << (8u * (k & 3u));
            hb_trace_log("AAPM    ", ((uint32_t)op << 16) | len, w[0]);
            if (len > 10u) hb_trace_log("AAPM2   ", w[1], w[2]);
        }
    }
#ifdef AAP_RELAY_DIAGNOSTIC
    aap_diag_leave(1u, diag_entered);
#endif
    return s_sinkbuf;
}

static uint8_t *ccb_base(unsigned *n_out)
{
    uint8_t *st = *(uint8_t **)(uintptr_t)STATE_PTR_VAR;
    if (!st || (uint32_t)(uintptr_t)st < 0x08000000u ||
        (uint32_t)(uintptr_t)st > 0x0c000000u - 8u)
        return 0;
    unsigned n = *(volatile uint16_t *)(st + 2);
    uint8_t *arr = *(uint8_t **)(st + 4);
    if (!arr || (uint32_t)(uintptr_t)arr < 0x08000000u || n == 0 || n > MAX_CCB)
        return 0;
    *n_out = n;
    return arr;
}

static void trace_peer_channels(const uint8_t peer[6])
{
    unsigned n = 0;
    uint8_t *arr = ccb_base(&n);
    if (!arr || (uintptr_t)arr > 0x0c000000u - n * CCB_SIZE) return;

    uint32_t peer0 = avrcp_test_u32(peer);
    uint32_t peer1 = (uint32_t)peer[4] | ((uint32_t)peer[5] << 8);
    uint32_t signature = 0x811c9dc5u;
    unsigned matches = 0;
    for (unsigned i = 0; i < n; i++) {
        uint8_t *ccb = arr + i * CCB_SIZE;
        if (ccb[0] != 2u || memcmp(ccb + 0x2eu, peer, 6u)) continue;
        uint32_t channel = ((uint32_t)avrcp_test_u16(ccb + 4u) << 16) |
                           avrcp_test_u16(ccb + 2u);
        signature = (signature ^ channel) * 16777619u;
        matches++;
    }

    int changed = !s_channel_snapshot_valid || s_channel_sig != signature ||
                  s_channel_peer0 != peer0 || s_channel_peer1 != peer1;
    int recorder_ready = btlog_block() != 0u;
    if (!changed && (!recorder_ready || s_channel_btl_logged)) return;
    if (changed) {
        s_channel_snapshot_valid = 1;
        s_channel_sig = signature;
        s_channel_peer0 = peer0;
        s_channel_peer1 = peer1;
        hb_trace_log("AAPCHN  ", matches, signature);
    } else {
        btl_mark("AAPCHN  ", matches, signature);
    }
    for (unsigned i = 0; i < n; i++) {
        uint8_t *ccb = arr + i * CCB_SIZE;
        if (ccb[0] != 2u || memcmp(ccb + 0x2eu, peer, 6u)) continue;
        uint32_t channel = ((uint32_t)avrcp_test_u16(ccb + 4u) << 16) |
                           avrcp_test_u16(ccb + 2u);
        if (changed) hb_trace_log("AAPCHN  ", channel, ccb[0]);
        else btl_mark("AAPCHN  ", channel, ccb[0]);
    }
    if (recorder_ready) s_channel_btl_logged = 1;
}

int hb_aap_avrcp_test_peer(unsigned cid, unsigned char peer[6])
{
    uint8_t *st = *(uint8_t **)(uintptr_t)STATE_PTR_VAR;
    uintptr_t state = (uintptr_t)st;
    if (state < 0x08000000u || state > 0x0c000000u - 8u) return 0;
    unsigned n = *(volatile uint16_t *)(st + 2);
    uint8_t *arr = *(uint8_t **)(st + 4);
    uintptr_t base = (uintptr_t)arr;
    if (!n || n > MAX_CCB || base < 0x08000000u ||
        base > 0x0c000000u - n * CCB_SIZE) return 0;
    return avrcp_test_peer(arr, n, cid, (uint32_t)(uintptr_t)&aap_sink | 1u, peer);
}

int hb_aap_avrcp_find_peer(unsigned *cid_out, uint8_t peer[6])
{
    unsigned n = 0;
    uint8_t *arr = ccb_base(&n);
    if (!cid_out || !peer || !arr ||
        (uintptr_t)arr > 0x0c000000u - n * CCB_SIZE)
        return 0;

    unsigned matches = 0;
    unsigned matched_cid = 0;
    uint8_t matched_peer[6];
    for (unsigned i = 0; i < n; i++) {
        uint8_t *ccb = arr + i * CCB_SIZE;
        if (ccb[0] != 2u || avrcp_test_u16(ccb + 4) != AVRCP_PSM) continue;
        unsigned cid = avrcp_test_u16(ccb + 2);
        uint8_t candidate[6];
        if (!hb_aap_avrcp_test_peer(cid, candidate)) continue;
        if (++matches > 1u) return 0;
        matched_cid = cid;
        memcpy(matched_peer, candidate, sizeof matched_peer);
    }
    if (matches != 1u) return 0;
    *cid_out = matched_cid;
    memcpy(peer, matched_peer, sizeof matched_peer);
    return 1;
}

static uint8_t *find_chan(uint16_t psm, int require_open)
{
    unsigned n = 0;
    uint8_t *arr = ccb_base(&n);
    if (!arr) return 0;
    for (unsigned i = 0; i < n; i++) {
        uint8_t *c = arr + i * CCB_SIZE;
        if (*(volatile uint16_t *)(c + 4) != psm) continue;
        if (require_open && c[0] != 2) continue;
        return c;
    }
    return 0;
}

/* Count L2CAP CCBs matching psm that are fully open (state 2).
 * Used to distinguish link-idle (one AVDTP = signalling only) from
 * A2DP streaming (two AVDTP = signalling + transport). */
static unsigned count_chan_open(uint16_t psm)
{
    unsigned n = 0, hits = 0;
    uint8_t *arr = ccb_base(&n);
    if (!arr) return 0;
    for (unsigned i = 0; i < n; i++) {
        uint8_t *c = arr + i * CCB_SIZE;
        if (c[0] != 2) continue;
        if (*(volatile uint16_t *)(c + 4) != psm) continue;
        hits++;
    }
    return hits;
}

/* ---- resident-side handshake -------------------------------------------------
 * AirPods drop the whole link if the AAP channel stays silent, so the resident
 * (not the app, which cannot be running yet) must send HELLO then SUB the moment
 * the channel is open. Firmware writer entry points are the same ones the app used. */
#define A_BS_INIT   0x08410557u
#define A_BS_PUT    0x0841057fu
#define A_L2C_WRITE 0x08415ac1u
static uint8_t s_f_hello[16] = { 0,0,4,0, 1,0,2,0, 0,0,0,0, 0,0,0,0 };
static uint8_t s_f_sub[10]   = { 4,0,4,0, 0x0f,0, 0xff,0xff,0xff,0xff };
static uint8_t s_bs[64] __attribute__((aligned(8)));
static uint8_t s_f_feat[14]  = { 4,0,4,0, 0x4d,0, 0xd7,0, 0,0,0,0,0,0 };   /* LibrePods' current flags (older docs: 0xff) */
static int s_tx;                 /* frames sent so far */
static unsigned s_tx_tries;
static uint32_t s_tx_ms;
static int s_in_adv;

/* Ask for the proximity ENC_KEY (opcode 0x30, type 4): the AirPods answer with opcode 0x31. It decrypts
 * the exact battery levels in their LE advertisements and proves an advertisement is from *our* AirPods. */
static uint8_t s_f_key[8] = { 4,0,4,0, 0x30,0, 0x04,0 };

static int aap_tx_with(uint8_t bs[64], const void *pkt, int len, unsigned cid)
{
    for (unsigned i = 0; i < 64u; i++) bs[i] = 0;
    if (((int (*)(void *, unsigned))A_BS_INIT)(bs, 2) != 0) return -1;
    int rc = ((int (*)(void *, const void *, int, unsigned))A_BS_PUT)(bs, pkt, len, 2);
    if (rc != 0) return rc;
    return ((int (*)(int, unsigned, unsigned, void *, int))A_L2C_WRITE)(0, cid, 0, bs, 0);
}

static int aap_tx(const void *pkt, int len, unsigned cid) { return aap_tx_with(s_bs, pkt, len, cid); }

/* L2CAP write status 0x194 = the firmware has no channel object for our CID yet (the remote has not
 * accepted the connection). That is "not ready", not a failure: wait 250 ms and try again without
 * spending the retry budget. (A slow accept used to burn all retries inside the first 90 ms and the
 * handshake was never sent.) */
#define RC_CHAN_NOT_READY 0x194
static uint32_t s_tx_block_ms;
static unsigned s_early;
static void not_ready_backoff(uint32_t now)
{
    if (s_tx_tries) s_tx_tries--;
    s_tx_block_ms = now + 250u;
    if (++s_early > 80u) s_tx_tries = 10u;      /* about 20 s of "not ready": give up until the next session */
}

/* The firmware accepts a write shortly before the channel is really open, and the AirPods then never answer:
 * no settings, handoff or stem volume until the next connection (2 of 3 early writes in recordings, none of
 * the later ones). So wait for the firmware's open event, and start over if they stay silent anyway. */
#define READY_WAIT_MS  8000u    /* send without the event after this */
#define ANSWER_MS      1500u    /* they normally answer the first frame within 0.5 s */
#define HELLO_ROUNDS   5u
static uint32_t s_chan_ms, s_hello_ms;
static unsigned s_hello_rounds;

static void aap_advance(void)
{
    int answered = s_ear_opens == s_aap.opens;    /* set by the first packet of a session */
    if (s_in_adv || (answered && s_tx >= 4)) return;
    uint8_t *c = find_chan(AAP_PSM, 1);
    if (!c) return;                               /* not open yet */
    unsigned cid = *(volatile uint16_t *)(c + 2);
    uint32_t now = hb_time_uptime_ms();
    if (!s_chan_ms) s_chan_ms = now | 1u;
    if (s_tx && !answered && s_hello_rounds < HELLO_ROUNDS && (int32_t)(now - s_hello_ms) >= (int32_t)ANSWER_MS) {
        s_hello_rounds++;
        s_tx = 0; s_tx_tries = 0; s_tx_block_ms = 0;
        hb_trace_log("AAPAGAIN", cid, s_hello_rounds);
    }
    if (s_tx >= 4 || s_tx_tries >= 10) return;
    if (!s_tx && s_ready_opens != s_aap.opens && (int32_t)(now - s_chan_ms) < (int32_t)READY_WAIT_MS) return;
    if ((int32_t)(now - s_tx_block_ms) < 0) return;
    s_in_adv = 1;
    if (s_tx == 0) {
        s_tx_tries++;
        hb_trace_log("AAPTX1  ", cid, s_tx_tries);
        int rc = aap_tx(s_f_hello, sizeof s_f_hello, cid);
        hb_trace_log("AAPTX1R ", (uint32_t)rc, 0);
        if (rc == RC_CHAN_NOT_READY) not_ready_backoff(now);
        if (rc == 0) { s_tx = 1; s_tx_ms = now; s_hello_ms = now; }
    } else if (s_tx == 1 && (int32_t)(now - s_tx_ms) >= 150) {
        s_tx_tries++;
        hb_trace_log("AAPTX2  ", cid, s_tx_tries);
        int rc = aap_tx(s_f_sub, sizeof s_f_sub, cid);
        hb_trace_log("AAPTX2R ", (uint32_t)rc, 0);
        if (rc == RC_CHAN_NOT_READY) not_ready_backoff(now);
        if (rc == 0) { s_tx = 2; s_tx_ms = now; }
    } else if (s_tx == 2 && (int32_t)(now - s_tx_ms) >= 150) {
        s_tx_tries++;
        hb_trace_log("AAPTX3  ", cid, s_tx_tries);
        int rc = aap_tx(s_f_feat, sizeof s_f_feat, cid);
        hb_trace_log("AAPTX3R ", (uint32_t)rc, 0);
        if (rc == RC_CHAN_NOT_READY) not_ready_backoff(now);
        if (rc == 0) { s_tx = 3; s_tx_ms = now; }
    } else if (s_tx == 3 && (int32_t)(now - s_tx_ms) >= 150) {
        s_tx_tries++;
        hb_trace_log("AAPTX4  ", cid, s_tx_tries);          /* key request */
        int rc = aap_tx(s_f_key, sizeof s_f_key, cid);
        hb_trace_log("AAPTX4R ", (uint32_t)rc, 0);
        if (rc == RC_CHAN_NOT_READY) not_ready_backoff(now);
        if (rc == 0) s_tx = 4;
    }
    s_in_adv = 0;
}

/* App asks for a noise-control mode by writing req_mode (1 off, 2 anc, 3 transp, 4 adaptive);
 * only the resident touches the channel. */
static uint8_t s_f_ctl[11] = { 4,0,4,0, 9,0, 0x0a, 1, 0,0,0 };
/* App asks to change a setting: req_ctl = 0x80000000 | id << 8 | value (1 on / 2 off for the toggles). */
static void aap_send_ctl(void)
{
    uint32_t q = s_aap.req_ctl;
    if (!(q & 0x80000000u) || s_tx < 4 || s_in_adv) return;
    s_aap.req_ctl = 0;
    unsigned id = (q >> 8) & 0xffu, v = q & 0xffu;
    if (id == 0 || id >= 0x42u) return;
    uint8_t *c = find_chan(AAP_PSM, 1);
    if (!c) return;
    s_in_adv = 1;
    s_f_ctl[6] = (uint8_t)id; s_f_ctl[7] = (uint8_t)v;
    hb_trace_log("AAPCTL  ", id, v);
    int rc = aap_tx(s_f_ctl, sizeof s_f_ctl, *(volatile uint16_t *)(c + 2));
    hb_trace_log("AAPCTLR ", (uint32_t)rc, 0);
    if (rc == 0) {
        /* The AirPods apply a setting write but never echo it: they announce their settings once, at connect
         * (recorder, 2026-11-25: a write of 0x28 = 2 at t=344 s was announced back as 0x28 = 2 at the next
         * connect, and likewise for 0x28 = 1 and 0x1b both ways). So a sent write is the current value; the
         * next announcement from the AirPods overwrites it with the truth. Mode changes (0x0d) do echo. */
        if (id < 64u) { s_aap.ctl_val[id] = (uint8_t)v; s_aap.ctl_seq[id]++; }
        hb_trace_log("AAPCTLW ", id, v);
    }
    s_in_adv = 0;
}

static uint8_t s_f_mode[11] = { 4,0,4,0, 9,0, 0x0d, 2, 0,0,0 };
static void aap_send_mode(void)
{
    uint32_t m = s_aap.req_mode;
    if (!m || s_tx < 3 || s_in_adv) return;
    s_aap.req_mode = 0;
    if (m < 1 || m > 4) return;
    uint8_t *c = find_chan(AAP_PSM, 1);
    if (!c) return;
    s_in_adv = 1;
    s_f_mode[7] = (uint8_t)m;
    hb_trace_log("AAPMODE ", m, 0);
    int rc = aap_tx(s_f_mode, sizeof s_f_mode, *(volatile uint16_t *)(c + 2));
    hb_trace_log("AAPMODER", (uint32_t)rc, 0);
    s_in_adv = 0;
}

/* ---- handoff ------------------------------------------------------------------ */
#define SELF_ADDR       0x08a8d790u    /* the nano's Bluetooth address in the firmware's system information.
                                        * Only trusted once the AirPods list the same address. */
#define MP_GLOBAL       0x088132f8u    /* MediaPlayer singleton, as in earpods.c */
#define MP_VTABLE       0x087a1af0u
#define HO_GAP_MS       90u
#define HO_SLOTS        4u
#define HO_DUMPS        6u
#define BT_DISPATCH_FN  0x084173dcu    /* run a callback on the Bluetooth task, as in airpods_volume_sync.c */

static hoff_rx_t s_ho_rx;
static hoff_state_t s_ho;
static uint32_t s_ho_session;                   /* which AAP session the state above belongs to */
static uint8_t s_ho_target[HOFF_DEVICES][6];
static uint8_t s_ho_media, s_ho_hijack;         /* targets still to be sent to, one bit each */
static uint8_t s_ho_own;                        /* ownership request still to be sent */
static uint8_t s_ho_streaming, s_ho_tries, s_ho_slot, s_ho_dumps;
static uint32_t s_ho_tx_ms;
static uint32_t s_ho_known;                     /* the AirPods listed us, so decisions are possible */
static uint32_t s_ho_dispatched, s_ho_wake_ms;
/* The stack keeps a pointer to an outgoing frame, not a copy, so consecutive frames need own buffers. The
 * UI poll sends with s_bs, so this task needs its own descriptors too. */
static uint8_t s_ho_frame[HO_SLOTS][HOFF_FRAME_MAX];
static uint8_t s_ho_bs[HO_SLOTS][64] __attribute__((aligned(8)));

static uint8_t auto_pressed(void);

static int media_playing(void)
{
    uintptr_t mp = *(volatile uintptr_t *)MP_GLOBAL;
    if (mp < 0x08000000u || mp > 0x0c000000u - 0x7au || (mp & 3u)) return 0;
    return *(volatile uint32_t *)mp == MP_VTABLE && *(volatile uint8_t *)(mp + 0x79u) == 1u;
}

static void handoff_queue(const uint8_t *self, int own, int streaming)
{
    uint8_t others = 0;
    for (unsigned i = 0; i < s_ho_rx.count; i++) {
        memcpy(s_ho_target[i], s_ho_rx.addr[i], 6);
        if (memcmp(s_ho_rx.addr[i], self, 6)) others |= (uint8_t)(1u << i);
    }
    s_ho_own = (uint8_t)own;
    s_ho_streaming = (uint8_t)streaming;
    s_ho_media = others;
    s_ho_hijack = own ? others : 0u;
    s_ho_tries = 0;
}

static int handoff_pending(void) { return s_ho_own || s_ho_media || s_ho_hijack; }

/* One frame per call: ownership, then our streaming state, then the request to let go. */
static void handoff_send(const uint8_t *self, unsigned cid, uint32_t now)
{
    if (!handoff_pending() || now - s_ho_tx_ms < HO_GAP_MS) return;
    uint8_t *f = s_ho_frame[s_ho_slot];
    uint8_t *mask = s_ho_media ? &s_ho_media : &s_ho_hijack;
    unsigned len, kind = 0, i = 0;
    if (s_ho_own) {
        static const uint8_t ctl[11] = { 4,0,4,0, 9,0, HOFF_CTL_OWNS, 1, 0,0,0 };
        memcpy(f, ctl, sizeof ctl);
        len = sizeof ctl;
    } else {
        while (!(*mask & (1u << i))) i++;
        kind = s_ho_media ? 1u : 2u;
        len = s_ho_media ? hoff_media(f, s_ho_target[i], self, s_ho_streaming)
                         : hoff_hijack(f, s_ho_target[i]);
    }
    int rc = len ? aap_tx_with(s_ho_bs[s_ho_slot], f, (int)len, cid) : -1;
    s_ho_slot = (uint8_t)((s_ho_slot + 1u) % HO_SLOTS);
    s_ho_tx_ms = now;
    hb_trace_log("HOTX    ", (kind << 8) | (kind ? i : 1u), (uint32_t)rc);
    if (rc && ++s_ho_tries < 5u) return;        /* try the same frame again */
    s_ho_tries = 0;
    if (s_ho_own) s_ho_own = 0;
    else *mask &= (uint8_t)~(1u << i);
}

/* Returns the open channel's cid, forgetting everything learned on an earlier session. */
static unsigned handoff_session(void)
{
    uint8_t *c = find_chan(AAP_PSM, 1);
    if (!c) return 0;
    unsigned cid = *(volatile uint16_t *)(c + 2);
    uint32_t session = (s_aap.opens << 16) | cid;
    if (session != s_ho_session) {
        s_ho_session = session;
        memset(&s_ho, 0, sizeof s_ho);
        memset(&s_ho_rx, 0, sizeof s_ho_rx);
        s_ho_own = s_ho_media = s_ho_hijack = s_ho_dumps = 0;
        s_ho_known = 0;
    }
    return cid;
}

static void self_addr(uint8_t self[6])
{
    for (unsigned i = 0; i < 6u; i++) self[i] = ((const volatile uint8_t *)SELF_ADDR)[i];
}

static void handoff_run(void)
{
    unsigned cid = handoff_session();
    if (!cid) return;
    uint8_t self[6];
    self_addr(self);
    /* The AirPods send the list once, usually before the handshake is finished: note it now, act later. */
    s_ho_known = hoff_find(&s_ho_rx, self) >= 0;
    if (s_tx < 4) return;
    if (!s_ho.started) s_ho.pressed = auto_pressed();
    uint32_t now = hb_time_uptime_ms();
    int playing = media_playing();
    hoff_action_t act = hoff_step(&s_ho, &s_ho_rx, self, playing, now);
    if (act != HOFF_NONE) hb_trace_log("HOACT   ", act, ((uint32_t)s_ho_rx.count << 8) | (uint32_t)playing);
    switch (act) {
    case HOFF_CLAIM:   handoff_queue(self, 1, 1); break;
    case HOFF_INFORM:  handoff_queue(self, 0, 1); break;
    case HOFF_STOPPED: handoff_queue(self, 0, 0); break;
    case HOFF_CONCEDE: s_ho_own = s_ho_media = s_ho_hijack = 0; break;
    default: break;
    }
    handoff_send(self, cid, now);
}

static void handoff_receive(const uint8_t *p, unsigned len)
{
    if (!handoff_session() || !hoff_receive(&s_ho_rx, p, len)) return;
    if (p[4] == 0x2eu) hb_trace_log("HOLIST  ", s_ho_rx.count, 0);
    if (p[4] == 0x0eu) hb_trace_log("HOSRC   ", s_ho_rx.src_type, (uint32_t)hoff_find(&s_ho_rx, s_ho_rx.src));
    if (p[4] == 0x11u) {
        hb_trace_log("HOREL   ", s_ho_rx.lost, len);
        if (s_ho_dumps < HO_DUMPS) {
            s_ho_dumps++;
            for (unsigned o = 12u; o < len && o < 172u; o += 8u) {
                uint32_t w[2] = { 0, 0 };
                for (unsigned k = 0; k < 8u && o + k < len; k++) w[k >> 2] |= (uint32_t)p[o + k] << (8u * (k & 3u));
                hb_trace_log("HORELD  ", w[0], w[1]);
            }
        }
    }
    handoff_run();
}

static void handoff_callback(void *arg)
{
    (void)arg;
    uint32_t lag = hb_time_uptime_ms() - s_ho_wake_ms;
    if (lag > 200u) hb_trace_log("HOLAG   ", lag, 0);
    __atomic_store_n(&s_ho_dispatched, 0u, __ATOMIC_RELEASE);
    handoff_run();
}

/* Called about ten times a second from the EarPods task, which keeps running with the screen off. Costs a
 * few reads unless playback changed or frames are waiting. */
void hb_aap_handoff_wake(void)
{
    if (!s_ho_on || !s_ho_known || s_tx < 4 ||
        (s_ho.started && !handoff_pending() && media_playing() == s_ho.playing && !s_ho.stop_ms)) return;
    if (!find_chan(AAP_PSM, 1) || __atomic_exchange_n(&s_ho_dispatched, 1u, __ATOMIC_ACQ_REL)) return;
    s_ho_wake_ms = hb_time_uptime_ms();
    if (((uint32_t (*)(void (*)(void *), void *, void *))(BT_DISPATCH_FN | 1u))(handoff_callback, 0, 0))
        __atomic_store_n(&s_ho_dispatched, 0u, __ATOMIC_RELEASE);
}

/* ---- automatic ear detection, connect to this iPod ----------------------------- */
#define AUTO_PATH        "/Apps/Data/airpods-settings.bin"
#define VOLMGR_GLOBAL    0x08812ce0u    /* as in airpods_volume_sync.c; the output route is the byte at +100 */
#define VOLMGR_VTABLE    0x087a04b0u
#define ROUTE_JACK       0u
#define ROUTE_BLUETOOTH  5u
#define HEADSET_PTR      0x08909204u    /* THeadset singleton; the type of what is plugged in is at +82 */
#define HEADSET_VTABLE   0x087eff50u
#define SERVICE_MANAGER  0x084127e4u    /* BT::ServiceManager singleton                              */
#define DEVICE_MANAGER   0x0841d3c0u    /* BT::DeviceManager singleton                               */
#define GET_DEVICE       0x0840cdc4u    /* getDevice(manager, address, create)                       */
#define CONNECT_SERVICES 0x082c8b38u    /* connectServices(manager, device, mask); 0 = started       */
#define PRESSED_MS       30000u     /* long enough for the AirPods to connect and list their devices */

static auto_file_t s_auto;
static uint32_t s_auto_dirty;                   /* the file is behind s_auto; the UI task writes it */
static ear_state_t s_ear;
static rejoin_state_t s_rejoin;
static uint32_t s_auto_session;                 /* the AirPods are connected, or were at the last look */
static uint32_t s_press_ms;                     /* when play was last pressed, 0 = not since starting up */

static uintptr_t singleton(uint32_t global, uint32_t vtable)
{
    uintptr_t o = *(volatile uintptr_t *)global;
    if (o < 0x08000000u || o > 0x0c000000u - 0x80u || (o & 3u)) return 0;
    return *(volatile uint32_t *)o == vtable ? o : 0;
}

static unsigned audio_route(void)
{
    uintptr_t v = singleton(VOLMGR_GLOBAL, VOLMGR_VTABLE);
    return v ? *(volatile uint8_t *)(v + 100u) : 0xffu;
}

/* Another device is playing through the AirPods. */
static int others_have_airpods(void)
{
    return s_ho_on && s_ho_known && s_ho_rx.src_type && memcmp(s_ho_rx.src, (const void *)SELF_ADDR, 6);
}

int hb_aap_playing_here(void)
{
    return media_playing() && audio_route() == ROUTE_BLUETOOTH && !others_have_airpods();
}

/* Music that was already playing when the AirPods connect must not take them from another device, but a press
 * of play must, including one made while the control channel was still opening. */
static uint8_t auto_pressed(void)
{
    return s_press_ms && hb_time_uptime_ms() - s_press_ms < PRESSED_MS;
}

static void auto_publish(void)
{
    s_aap.prefs = PREF_AVAILABLE | s_auto.prefs;
    s_aap.remembered = s_auto.known;
}

static void auto_load(void)
{
    if (!auto_file_ok(&s_auto, hb_fs_read(AUTO_PATH, &s_auto, sizeof s_auto))) {
        memset(&s_auto, 0, sizeof s_auto);
        s_auto.magic = AUTO_MAGIC;
        s_auto.prefs = PREF_EAR_DETECT | PREF_AUTO_CONNECT;
        s_auto.last_here = 1;
    }
    auto_publish();
}

/* Play was pressed or Connect was tapped. Does what tapping the AirPods in Settings > Bluetooth does, and like
 * Settings may call it from any task: it takes the firmware's locks and only queues the work. */
static void auto_connect(uint32_t why)
{
    if (!s_auto.known) return;
    void *devices = ((void *(*)(void))(DEVICE_MANAGER | 1u))();
    void *services = ((void *(*)(void))(SERVICE_MANAGER | 1u))();
    void *device = devices ? ((void *(*)(void *, const uint8_t *, int))(GET_DEVICE | 1u))(devices, s_auto.addr, 0) : 0;
    int rc = -1;                                /* no longer paired */
    if (device && services)
        rc = ((int (*)(void *, void *, uint32_t))(CONNECT_SERVICES | 1u))(services, device, 0xffffffffu);
    hb_trace_log("AUTOCON ", why, (uint32_t)rc);
}

/* On the UI task: settings from the app, the AirPods to remember, and the file. */
static void auto_requests(void)
{
    uint32_t req = s_aap.req_prefs;
    if (req) {
        s_aap.req_prefs = 0;
        uint8_t prefs = (uint8_t)(req & (PREF_EAR_DETECT | PREF_AUTO_CONNECT));
        if (prefs != s_auto.prefs) { s_auto.prefs = prefs; s_auto_dirty = 1; }
    }
    if (s_bd_valid && s_aap.cid && s_aap.rx_count && s_ear_opens == s_aap.opens &&
        (!s_auto.known || memcmp(s_auto.addr, s_bd, 6))) {
        s_auto.known = 0;
        memcpy(s_auto.addr, s_bd, 6);
        s_auto.known = 1;
        s_auto_dirty = 1;
    }
    auto_publish();
    if (s_aap.req_connect) {
        s_aap.req_connect = 0;
        if (!s_aap.link_avdtp) auto_connect(2u);
    }
    if (__atomic_exchange_n(&s_auto_dirty, 0u, __ATOMIC_ACQ_REL) &&
        !hb_fs_write(AUTO_PATH, &s_auto, sizeof s_auto))
        hb_trace_log("AUTOFILE", 0, 0);         /* the settings hold until the next restart */
}

/* Called about ten times a second from the EarPods task, screen on or off. */
void hb_aap_auto_poll(void)
{
    uint32_t now = hb_time_uptime_ms();
    int playing = media_playing();
    unsigned linked = count_chan_open(AVDTP_PSM);

    if (linked && s_aap.cid && s_ear_opens == s_aap.opens) s_auto_session = 1;
    if (!linked && s_auto_session) {
        s_auto_session = 0;
        uint8_t self[6];
        self_addr(self);
        uint8_t last = (uint8_t)rejoin_was_last(others_have_airpods(), s_ho_known && hoff_joining(&s_ho_rx, self));
        if (last != s_auto.last_here) { s_auto.last_here = last; s_auto_dirty = 1; }
        hb_trace_log("AUTOEND ", last, s_ho_rx.count);
    }

    /* Only look at what is plugged in when it matters. */
    int allowed = s_auto.known && ((s_auto.prefs & PREF_AUTO_CONNECT) || s_auto.last_here);
    if (allowed && playing && !linked) {
        uintptr_t h = singleton(HEADSET_PTR, HEADSET_VTABLE);
        unsigned route = audio_route();
        allowed = (route == ROUTE_JACK || route == ROUTE_BLUETOOTH) && !(h && *(volatile uint16_t *)(h + 82u));
    }
    if (playing && s_rejoin.started && !s_rejoin.playing && now - s_rejoin.stop_ms >= REJOIN_GAP_MS)
        s_press_ms = now | 1u;
    if (rejoin_step(&s_rejoin, playing, linked != 0, allowed, now)) auto_connect(1u);

    int known = (s_auto.prefs & PREF_EAR_DETECT) && linked && s_aap.cid && s_ear_opens == s_aap.opens;
    ear_action_t act = ear_step(&s_ear, known ? s_aap.ear_l : -1, known ? s_aap.ear_r : -1, playing,
                                audio_route() == ROUTE_BLUETOOTH && !others_have_airpods(), now);
    if (act == EAR_NONE) return;
    uintptr_t mp = singleton(MP_GLOBAL, MP_VTABLE);
    hb_trace_log("AUTOEAR ", act, ((uint32_t)s_aap.ear_l << 8) | (uint32_t)s_aap.ear_r);
    if (!mp) return;
    void *const *vt = *(void *const *const *)mp;
    if (act == EAR_PAUSE) ((void (*)(void *, int32_t))vt[0x110u / 4u])((void *)mp, 0);
    else if (*(volatile uint8_t *)(mp + 0x79u) == 2u) ((void (*)(void *))vt[0x118u / 4u])((void *)mp);
}

/* Called from the resident's dispatch hook. Cheap when nothing needs doing:
 * two table scans and a byte read. */
static int aap_poll_body(void);
int hb_aap_poll(void)
{
    /* Two overlapping polls could each open a channel on the same link. */
    if (__atomic_exchange_n(&s_poll_busy, 1u, __ATOMIC_ACQUIRE)) return 0;
#ifdef AAP_RELAY_DIAGNOSTIC
    int diag_entered = aap_diag_enter(0u);
#endif
    int rc = aap_poll_body();
#ifdef AAP_RELAY_DIAGNOSTIC
    aap_diag_leave(0u, diag_entered);
#endif
    s_poll_ms = hb_time_uptime_ms();
    __atomic_store_n(&s_poll_busy, 0u, __ATOMIC_RELEASE);
    return rc;
}

/* Driven by the resident's Home-controller timer on the UI task. Home dispatch goes quiet as soon as
 * the user leaves the home screen, so without this the channel (and with it volume sync) only came
 * up if the AirPods app was opened. Returns the delay until the next call, in ms. */
#define BG_IDLE_MS     1000u
#define BG_BUSY_MS     250u    /* an open or the handshake is in progress */
#define BG_SETTLE_MS   2000u   /* let the audio link finish coming up before opening on it */
#define BG_YIELD_MS    500u    /* the app or Home dispatch is already polling */
unsigned hb_aap_background_poll(void)
{
    uint32_t now = hb_time_uptime_ms();
    if (!count_chan_open(AVDTP_PSM)) s_link_ms = 0;
    else if (!s_link_ms) s_link_ms = now | 1u;

    if (s_poll_ms && now - s_poll_ms < BG_YIELD_MS && !s_pending_ms && (!s_was_open || s_tx >= 4))
        return BG_IDLE_MS;
    if (s_link_ms && !find_chan(AAP_PSM, 1) && !s_pending_ms &&
        (int32_t)(now - s_link_ms) < (int32_t)BG_SETTLE_MS)
        return BG_BUSY_MS;
    hb_aap_poll();
    return s_pending_ms || (s_was_open && s_tx < 4 && s_tx_tries < 10) ? BG_BUSY_MS : BG_IDLE_MS;
}

static int aap_poll_body(void)
{
    if (!s_ready_published) publish();
    aap_le_poll();                                  /* LE scan control: a few compares when idle */
    s_aap.link_avdtp = count_chan_open(AVDTP_PSM);  /* the page shows "connect your AirPods" when this is 0 */
    auto_requests();

    /* Trace every entry so we can confirm the poll is firing at all.
     * (The trace ring survives resets; see ./start trace N.) */
    s_aap.polls++;
    if ((s_aap.polls & 0x3ff) == 1)                 /* 1 in 32 to keep the ring useful */
        hb_trace_log("AAPQ    ", s_aap.polls, s_aap.want_open);

    unsigned audio_cid = 0;
    uint8_t audio_peer[6];
    uint8_t *aap = find_chan(AAP_PSM, 1);
    int connected = aap && hb_aap_avrcp_find_peer(&audio_cid, audio_peer);
    if (s_volume_peer_seen && (!connected || s_volume_peer_cid != audio_cid ||
        memcmp(audio_peer, s_volume_peer, sizeof audio_peer) ||
        avrcp_test_u16(aap + 2) != (unsigned)s_aap.cid)) {
        hb_trace_log("AVRCPPE", s_volume_peer_cid, 0u);
        s_volume_peer_seen = 0;
        s_channel_snapshot_valid = 0;
        s_channel_btl_logged = 0;
        aap_volume_sync_peer_disconnected();
    }
    if (connected) {
        trace_peer_channels(audio_peer);
        if (!s_volume_peer_seen) {
            hb_trace_log("AVRCPPE", audio_cid, 1u);
            s_volume_peer_seen = 1;
            s_volume_peer_cid = audio_cid;
            memcpy(s_volume_peer, audio_peer, sizeof audio_peer);
        }
        aap_volume_sync_peer_connected(audio_cid, audio_peer);
    }

    if (aap) {
        s_aap.cid = (int32_t)*(volatile uint16_t *)(aap + 2);
        s_aap.state = (aap[0x34] >= 3 && aap[0x34] <= 5) ? 2u : 1u;
        s_was_open = 1; s_fail = 0; s_pending_ms = 0;
        aap_advance();
        aap_send_mode();
        aap_send_ctl();
        return 0;
    }
    s_aap.state = 0;
    s_aap.cid = 0;
    s_tx = 0; s_tx_tries = 0; s_early = 0; s_tx_block_ms = 0;
    s_chan_ms = 0; s_hello_rounds = 0;
    if (s_was_open) {                       /* session just ended */
        s_channel_snapshot_valid = 0;
        s_channel_btl_logged = 0;
        s_was_open = 0;
        s_need_new_link = 1;
        s_aap.mode_seen = -1;
        hb_trace_log("AAPEND  ", s_aap.opens, hb_time_uptime_ms());
    }
    if (s_aap.want_open == 2) s_pending_ms = 0;
    if (s_pending_ms) {
        if ((int32_t)(hb_time_uptime_ms() - s_pending_ms) < 8000) return 0;  /* in flight */
        s_pending_ms = 0; s_fail++;          /* never reached open */
        hb_trace_log("AAPSTUCK", s_fail, 0);
    }
    if (s_aap.link_avdtp == 0) {             /* the AirPods link is gone: whatever comes back is a NEW link, */
        s_need_new_link = 0;                 /* even if the firmware reuses the same AVDTP cid (it does)      */
        s_fail = 0;
    }
    if (s_aap.want_open == 2) {              /* the user tapped "Try again": forget every back-off */
        s_need_new_link = 0; s_fail = 0; s_next_ms = 0; s_pending_ms = 0; s_settle = 0;
        s_aap.want_open = 1;
        hb_trace_log("AAPRETRY", 0, 0);
    }
    if (s_fail >= 3) return 0;               /* give up until the link drops or the user retries */

    /* User-initiated only: the app sets want_open on the Connect tap. We
     * never fire the open unless the user has explicitly asked, so audio
     * is never disturbed unless they actually want the control channel. */
    if (!s_aap.want_open) {
        s_settle = 0;
        return 0;
    }

    /* Cache BD_ADDR and the MTU/flush words from any live AVDTP CCB.
     * l2cap_open validates cfg: [0]=MTU (>=0x80), [2]=flush (0xffff or <=0x4ff),
     * [8]=mode, which MUST be 0 or 3 (anything else returns 0x1ea). cfg+0x10 may be
     * null. So only the first 8 bytes may come from the CCB; the rest stays zero.
     * (Copying 24 bytes put CCB garbage in cfg[8] and every open failed 0x1ea.) */
    {
        uint8_t *av_tmp = find_chan(AVDTP_PSM, 1);
        if (av_tmp) {
            for (unsigned i = 0; i < sizeof s_cfg; i++) s_cfg[i] = 0;
            for (int i = 0; i < 8; i++) s_cfg[i] = av_tmp[0x40 + i];
            for (int i = 0; i < 6; i++) s_bd[i] = av_tmp[0x2e + i];
            s_bd_valid = 1;
        }
    }

    unsigned avdtp = count_chan_open(AVDTP_PSM);
    if (avdtp != s_prev_avdtp) { hb_trace_log("AAPG    ", avdtp, s_prev_avdtp); s_prev_avdtp = avdtp; }

    if (avdtp == 0) {
        /* Link is down (AirPods drop it when playback pauses): an open now only
         * leaves a dead channel record. Wait for the link to come back. */
        s_aap.open_rc = RC_SKIP_NO_AVDTP;
        s_settle = 0;
        return 0;
    }

    if (s_need_new_link) {
        uint8_t *av = find_chan(AVDTP_PSM, 1);
        unsigned avcid = av ? *(volatile uint16_t *)(av + 2) : 0;
        if (avcid == s_open_avcid) return 0;    /* same link the last session ended on */
        s_need_new_link = 0;
    }

    if (s_next_ms && (int32_t)(hb_time_uptime_ms() - s_next_ms) < 0) return 0;

    if (++s_settle < SETTLE_TICKS) {
        s_aap.open_rc = RC_SKIP_SETTLING;
        return 0;
    }
    /* cfg and BD_ADDR already populated above; cfg+0x10 is now a valid ptr */

    void *sink = (void *)((unsigned)(uintptr_t)&aap_sink | 1u);
    uint16_t cid = 0;
    s_aap.opens++;
    {
        uint8_t *av = find_chan(AVDTP_PSM, 1);
        s_open_avcid = av ? *(volatile uint16_t *)(av + 2) : 0;
    }
    s_next_ms = hb_time_uptime_ms() + 4000u;
    hb_trace_log("AAPOPEN ", AAP_PSM, 0);
    int rc = ((int (*)(void *, void *, void *, int, void *, void *, void *, void *))
              A_L2C_OPEN)(sink, sink, sink, AAP_PSM, s_bd, s_cfg, &cid, s_cfg);
    s_aap.open_rc = rc;
    s_settle = 0;
    hb_trace_log("AAPDONE ", (uint32_t)rc, cid);
    if (rc == 0) {
        s_aap.cid = (int32_t)cid;
        s_aap.state = 1;
        s_pending_ms = hb_time_uptime_ms() | 1u;
    } else {
        s_fail++;
    }
    return rc;
}

/* airpods_extension.c: AirPods support as an add-on to an existing resident.
 *
 * The AirPods app appends this image to the installed /Library/resident.hbapp and makes it the entry. At boot it
 * runs the entry it took over (NanoApps, with whatever other add-ons it carries), and then wraps what that set up:
 *   - the Home controller's action and message slots, to install the Bluetooth hooks and to keep polling;
 *   - the firmware's volume setter, on top of the resident's own EarPods hook;
 *   - the shared trace function, to answer the app's service query.
 * No byte of the resident or of another add-on is relied on or changed. If the resident already has AirPods
 * support, or its hooks are not in place, the add-on stays out of the way. */
#include "hb_sdk.h"
#include "hb_heap.h"
#include "hb_shared.h"
#include "hb_extension.h"
#include "hb_aap_shared.h"
#include "hb_silver_uitask.h"
#include "hb_silver_timer_addrs.h"
#include "compat_fixes.h"
#include "media_memory.h"
#include "airpods_extension.h"
#include <stddef.h>
#include <string.h>

hb_aap_state_t *hb_aap_shared_state(void);
void payload_entry(void *image_base, uint32_t image_span, uint32_t resident_version);

#define STR2(x) #x
#define STR(x)  STR2(x)
__asm__(
    ".pushsection .data.record,\"aw\"\n"
    ".balign 4\n"
    ".global airpods_ext_record\n"
    "airpods_ext_record:\n"
    ".ascii \"N7AIRPODS_EXTENSION_REC\\0\"\n"
    ".word " STR(AIRPODS_EXT_VERSION) "\n"
    ".word 0\n"
    ".word payload_entry\n"             /* start: filled in when the add-on is appended */
    ".word _end\n"
    ".word payload_entry\n"
    ".word payload_entry\n"             /* next_entry: filled in, too */
    ".popsection\n");
extern const volatile airpods_ext_record_t airpods_ext_record;

typedef void (*entry_fn)(void *, uint32_t, uint32_t);
typedef int (*dispatch_fn)(void *self, const char *name, void *msg);
typedef int (*message_fn)(void *self, void *msg);

static int in_dram(uint32_t a) { return a >= 0x08000000u && a < 0x0c000000u; }

/* ---- the service query ---- */
static void (*s_prev_trace)(const char *tag, uint32_t v1, uint32_t v2);

static void trace_hook(const char *tag, uint32_t service, uint32_t result_address)
{
    static const char query[] = HB_EXTENSION_QUERY_TAG;
    if ((service == HB_EXTENSION_AAP_SERVICE || service == AIRPODS_EXT_VERSION_SERVICE) && !(result_address & 3u) && in_dram(result_address) &&
        in_dram((uint32_t)(uintptr_t)tag) && memcmp(tag, query, sizeof query - 1u) == 0) {
        hb_extension_query_result_t *result = (hb_extension_query_result_t *)(uintptr_t)result_address;
        result->magic = HB_EXTENSION_QUERY_MAGIC;
        result->abi = HB_EXTENSION_QUERY_ABI;
        result->size = sizeof *result;
        result->service = service == HB_EXTENSION_AAP_SERVICE ? (uint32_t)(uintptr_t)hb_aap_shared_state()
                                                              : (uint32_t)(uintptr_t)&airpods_ext_record;
        return;
    }
    s_prev_trace(tag, service, result_address);
}

/* The one shared block in the resident's memory. */
static hb_shared_t *find_shared(uint32_t base, uint32_t span)
{
    hb_shared_t *found = 0;
    uint32_t off;
    if ((base & 3u) || span < sizeof(hb_shared_t) || span > 1024u * 1024u) return 0;
    for (off = 0; off <= span - offsetof(hb_shared_t, prepare_unload); off += 4u) {
        hb_shared_t *s = (hb_shared_t *)(uintptr_t)(base + off);
        uint32_t trace;
        if (s->magic != HB_SHARED_MAGIC || s->version != HB_SHARED_VERSION) continue;
        trace = (uint32_t)(uintptr_t)s->trace;
        if (!(trace & 1u) || !in_dram(trace)) continue;      /* the constant pair elsewhere in the image */
        if (found) return 0;
        found = s;
    }
    return found;
}

/* Residents that had AirPods support built in before the query existed announced it behind one of these fields.
 * Support that the installer switched off answers the query with a state that was never set up. */
static int built_in_support(hb_shared_t *s, uint32_t limit)
{
    const uint32_t at[] = { offsetof(hb_shared_t, statusicon) + sizeof s->statusicon,
                            offsetof(hb_shared_t, bt), offsetof(hb_shared_t, net) + sizeof s->net };
    void *service;
    if (hb_extension_query(s, HB_EXTENSION_AAP_SERVICE, &service) && *(volatile uint32_t *)service == HB_AAP_SHARED_MAGIC)
        return 1;
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
        uint32_t a = (uint32_t)(uintptr_t)s + at[i];
        if (a + 8u <= limit && *(volatile uint32_t *)(uintptr_t)a == HB_AAP_SHARED_MAGIC) return 1;
    }
    return 0;
}

/* ---- firmware code patches ----
 * A task may be running the code being changed, and the instruction cache cannot be invalidated from here. So write
 * with interrupts off (`masked`; not for anything that reads files), then run straight-line code to push every old line out (as earpods.c does). */
static inline uint32_t irq(uint32_t selector, uint32_t flags)
{
    register uint32_t r0  __asm__("r0")  = flags;
    register uint32_t r12 __asm__("r12") = selector;
    __asm__ volatile("svc #70" : "+r"(r0), "+r"(r12) : : "r1", "r2", "r3", "cc", "memory");
    return r0;
}

#define SLED_BYTES (512u * 1024u)
static int with_code_patches(int (*patch)(void), int masked)
{
    uint32_t *raw = (uint32_t *)hb_os_alloc(SLED_BYTES + 32u), *sled, flags, i;
    int result;
    flags = 0;
    if (!raw) return -1;
    sled = (uint32_t *)(((uintptr_t)raw + 31u) & ~(uintptr_t)31u);
    for (i = 0; i + 1u < SLED_BYTES / 4u; i++) sled[i] = 0xE1A00000u;      /* ARM mov r0, r0 */
    sled[i] = 0xE12FFF1Eu;                                                  /* ARM bx lr      */
    hb_icache_invalidate((uint32_t)(uintptr_t)sled, SLED_BYTES);
    if (masked) flags = irq(0u, 0u);
    result = patch();
    __asm__ volatile("dsb sy\n\tisb sy" : : : "memory");
    ((void (*)(void))(uintptr_t)sled)();
    __asm__ volatile("isb sy" : : : "memory");
    if (masked) (void)irq(1u, flags);
    hb_os_free(raw);
    return result;
}

/* ---- the volume setter ---- */
#define VOL_SET 0x081e47a8u
static const uint8_t VOL_SET_STOCK[10] = { 0x2d,0xe9,0xf0,0x47, 0x04,0x46, 0x00,0x20, 0x02,0x29 };
typedef int (*vol_set_fn)(void *mgr, uint32_t route, uint32_t vol, uint32_t a3, uint32_t a4, uint32_t a5);
static uint8_t s_vol_tramp[32] __attribute__((aligned(8)));
static vol_set_fn s_vol_prev;

static int vol_set_hook(void *mgr, uint32_t route, uint32_t vol, uint32_t a3, uint32_t a4, uint32_t a5)
{
    if (!stock_volume_sync_allow_route(route)) return -1;
    vol = stock_volume_sync_limit(mgr, route, vol);
    int r = s_vol_prev(mgr, route, vol, a3, a4, a5);
    aap_volume_sync_local_set(mgr, route);
    return r;
}

/* Where an entry jump written by the SDK leads: movw/movt/bx r12, or ldr pc,[pc] and a literal. 0 = neither. */
static uint32_t jump_target(const uint8_t *p)
{
    uint16_t h[5];
    uint32_t t = 0;
    memcpy(h, p, sizeof h);
    if ((h[0] & 0xfbf0u) == 0xf240u && (h[2] & 0xfbf0u) == 0xf2c0u && (h[1] & 0x8f00u) == 0x0c00u &&
        (h[3] & 0x8f00u) == 0x0c00u && h[4] == 0x4760u) {
        for (int i = 2; i >= 0; i -= 2)
            t = t << 16 | (h[i] & 0xfu) << 12 | ((h[i] >> 10) & 1u) << 11 | ((h[i + 1] >> 12) & 7u) << 8 |
                (h[i + 1] & 0xffu);
    } else if (h[0] == 0xf8dfu && h[1] == 0xf000u) {
        t = (uint32_t)h[3] << 16 | h[2];
    }
    return (t & 1u) && in_dram(t) ? t : 0;
}

static int patch_volume(void)
{
    uint32_t target;
    if (memcmp((const void *)VOL_SET, VOL_SET_STOCK, sizeof VOL_SET_STOCK) == 0) {
        s_vol_prev = (vol_set_fn)((uintptr_t)s_vol_tramp | 1u);
        hb_silver_patch_function_stock(VOL_SET, (void *)&vol_set_hook, s_vol_tramp, VOL_SET_STOCK,
                                       sizeof VOL_SET_STOCK);
        return 1;
    }
    target = jump_target((const uint8_t *)VOL_SET);
    if (!target) return 0;
    s_vol_prev = (vol_set_fn)(uintptr_t)target;
    hb_silver_repoint_function(VOL_SET, (void *)&vol_set_hook);
    return 2;
}

/* ---- the background task ---- */
#define OS_SLEEP_MS   0x0842b1ddu
#define OS_TASK_ALLOC 0x083d4e28u
#define OS_TASK_NAME  0x083d3cc4u
#define OS_TASK_INIT  0x083d26ccu
#define OS_TASK_START 0x083d2700u
static uint8_t s_task_stack[8192] __attribute__((aligned(8)));

static void airpods_task(void)
{
    for (;;) {
        stock_volume_sync_poll();
        ((void (*)(uint32_t, uint32_t))OS_SLEEP_MS)(100u, 0u);
    }
}

static void task_start(void)
{
    void *t = ((void *(*)(void))OS_TASK_ALLOC)();
    if (!t) return;
    ((void (*)(void *, const char *))OS_TASK_NAME)(t, "AirPodsTask");
    ((void (*)(void *, uint32_t, void *, uint32_t, void (*)(void)))OS_TASK_INIT)
        (t, 8u, s_task_stack, sizeof s_task_stack, airpods_task);
    ((void (*)(void *))OS_TASK_START)(t);
}

/* ---- the Home controller: installs the hooks once, then polls on a timer that works on every screen ---- */
typedef void (*timer_ctor_fn)(void *timer, void *owner, void *a, void *b);
typedef void (*timer_set_fn)(void *timer, long long ms);
typedef void (*timer_fn)(void *timer);
static uint8_t s_timer[128] __attribute__((aligned(8)));
static void *s_timer_owner;
static dispatch_fn s_prev_dispatch;
static message_fn s_prev_message;

static void timer_start(uint32_t ms)
{
    ((timer_set_fn)(A_TIMER_SET | 1u))(s_timer, (long long)ms);
    ((timer_fn)(A_TIMER_START | 1u))(s_timer);
}

static void timer_bind(void *self)
{
    if (s_timer_owner == self) return;
    if (s_timer_owner) {                /* Home was rebuilt: move to the live controller */
        ((timer_fn)(A_TIMER_STOP | 1u))(s_timer);
        ((timer_fn)(A_TIMER_DESTROY | 1u))(s_timer);
    }
    ((timer_ctor_fn)(A_TIMER_CTOR | 1u))(s_timer, self, 0, 0);
    s_timer_owner = self;
    timer_start(1000u);
}

static int patch_bluetooth(void)
{
    int rec = btlog_install(), did = did_spoof_install();
    return rec | did << 8;
}

/* Themer needs a free block the firmware reports as 4 MB, which this add-on may have broken into. */
#define BIG_APP_BLOCK (4u * 1024u * 1024u)

static int dispatch_hook(void *self, const char *name, void *msg)
{
    static uint8_t installed;
    int first = !installed, r, hooked;
    hb_aap_poll();
    if (first) {
        installed = 1;
        /* Before Bluetooth starts, and before the resident's first dispatch, which reads files and yields. */
        hb_trace_log("APXBT   ", (uint32_t)with_code_patches(patch_bluetooth, 0), 0);
    }
    r = s_prev_dispatch(self, name, msg);
    if (first) {                        /* now the resident's own volume hook, if it has one, is in place */
        hooked = with_code_patches(patch_volume, 1);
        hb_trace_log("APXVOL  ", (uint32_t)hooked, 0);
        if (hooked > 0) {
            (void)aap_volume_sync_init(1);
            (void)stock_volume_sync_init(1);
        }
        task_start();
        if (hb_os_heap_largest() < BIG_APP_BLOCK) (void)media_make_room(BIG_APP_BLOCK);
        hb_trace_log("APXREADY", hb_os_heap_largest(), hb_os_heap_free());
    }
    timer_bind(self);
    return r;
}

static int message_hook(void *self, void *msg)
{
    if (msg && *(uint32_t *)((char *)msg + 4u) == 16u && *(void **)((char *)msg + 8u) == (void *)s_timer) {
        timer_start(hb_aap_background_poll());
        return 1;
    }
    return s_prev_message(self, msg);
}

__attribute__((used, noinline))
void payload_entry(void *image_base, uint32_t image_span, uint32_t resident_version)
{
    uint32_t base = (uint32_t)(uintptr_t)image_base, dispatch;
    hb_shared_t *shared;

    ((entry_fn)((uintptr_t)airpods_ext_record.next_entry | 1u))(image_base, image_span, resident_version);
    if (airpods_ext_record.disabled) return;

    /* The resident gave up, or this is not the resident it was written for: leave everything as it is. */
    dispatch = *(volatile uint32_t *)(HB_SILVER_HOME_VTABLE + HB_SILVER_HOME_DISPATCH_SLOT);
    if (dispatch < base || dispatch - base >= image_span) return;
    shared = find_shared(base, image_span);
    if (!shared || built_in_support(shared, base + image_span)) return;

    hb_shared = shared;
    hb_aap_init();
    s_prev_trace = shared->trace;
    s_prev_dispatch = (dispatch_fn)(uintptr_t)dispatch;
    s_prev_message = (message_fn)(uintptr_t)
        *(volatile uint32_t *)(HB_SILVER_HOME_VTABLE + HB_SILVER_HOME_MESSAGE_SLOT);
    __asm__ volatile("dsb sy" : : : "memory");
    shared->trace = trace_hook;
    hb_silver_uitask_hook(HB_SILVER_HOME_VTABLE, HB_SILVER_HOME_MESSAGE_SLOT, (void *)&message_hook);
    hb_silver_uitask_hook(HB_SILVER_HOME_VTABLE, HB_SILVER_HOME_DISPATCH_SLOT, (void *)&dispatch_hook);
    hb_trace_log("APXARMED", base, image_span);
}

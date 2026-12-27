#include "hb_extension.h"
#include "hb_silver_uitask.h"
#include "aap_extension.h"
#include <stddef.h>
#include <string.h>

__asm__(
    ".pushsection .text\n"
    ".global aap_extension_origin\n"
    "aap_extension_origin:\n"
    ".hword 0xbf00\n"
    ".popsection\n"
    ".pushsection .data\n"
    ".balign 4\n"
    ".global aap_original_entry\n"
    "aap_original_entry: .word aap_extension_origin\n"
    ".popsection\n");

typedef void (*resident_entry_fn)(void *, uint32_t, uint32_t);
extern resident_entry_fn aap_original_entry;

static void (*s_previous_trace)(const char *, uint32_t, uint32_t);
static hb_aap_state_t *s_service_state;
static volatile uint32_t s_active;

__attribute__((section(".rodata.aap_marker"), used, aligned(4)))
const char aap_extension_marker[] = "NANOAPPS_AAP_EXTENSION_V1";
const char *volatile aap_extension_marker_ref = aap_extension_marker;

static int in_dram(uint32_t address)
{
    return address >= 0x08000000u && address < 0x0c000000u;
}

static hb_shared_t *find_shared(void *image_base, uint32_t image_span)
{
    uint32_t base = (uint32_t)(uintptr_t)image_base;
    uint32_t offset;
    const uint32_t prefix_size = offsetof(hb_shared_t, trace) +
                                 sizeof(((hb_shared_t *)0)->trace);
    hb_shared_t *found = 0;

    if (!image_base || (base & 3u) || image_span < prefix_size ||
        image_span > 1024u * 1024u || base > 0xffffffffu - image_span)
        return 0;

    for (offset = 0; offset <= image_span - prefix_size; offset += 4u) {
        hb_shared_t *candidate = (hb_shared_t *)(uintptr_t)(base + offset);
        uint32_t trace;

        if (candidate->magic != HB_SHARED_MAGIC ||
            candidate->version != HB_SHARED_VERSION)
            continue;
        trace = (uint32_t)(uintptr_t)candidate->trace;
        if (!in_dram(trace & ~1u) || !(trace & 1u) || found)
            return 0;
        found = candidate;
    }

    return found;
}

static int find_legacy_aap(void *image_base, uint32_t image_span,
                           hb_shared_t *shared, hb_aap_state_t **state)
{
    const uint32_t offsets[] = {
        offsetof(hb_shared_t, statusicon) + sizeof(((hb_shared_t *)0)->statusicon),
        offsetof(hb_shared_t, net) + sizeof(((hb_shared_t *)0)->net)
    };
    uint32_t base = (uint32_t)(uintptr_t)image_base;
    uint32_t shared_offset = (uint32_t)(uintptr_t)shared - base;
    hb_aap_state_t *found = 0;

    for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
        uint32_t address, poll;
        volatile uint32_t *slot;
        hb_aap_state_t *candidate;

        if (shared_offset > image_span || offsets[i] > image_span - shared_offset ||
            image_span - shared_offset - offsets[i] < 2u * sizeof(uint32_t))
            continue;
        slot = (volatile uint32_t *)(uintptr_t)(base + shared_offset + offsets[i]);
        if (slot[0] != HB_AAP_SHARED_MAGIC)
            continue;
        address = slot[1];
        if ((address & 3u) || address < base || address - base > image_span ||
            image_span - (address - base) < sizeof(hb_aap_state_t))
            return -1;
        candidate = (hb_aap_state_t *)(uintptr_t)address;
        poll = (uint32_t)(uintptr_t)candidate->poll;
        if (candidate->magic != HB_AAP_SHARED_MAGIC ||
            candidate->abi != HB_AAP_SHARED_ABI || candidate->size != sizeof *candidate ||
            !(poll & 1u) || (poll & ~1u) < base || (poll & ~1u) - base >= image_span ||
            (found && found != candidate))
            return -1;
        found = candidate;
    }

    *state = found;
    return found ? 1 : 0;
}

static int tag_matches(const char *tag)
{
    static const char query_tag[] = HB_EXTENSION_QUERY_TAG;
    uint32_t address = (uint32_t)(uintptr_t)tag;

    if (!tag || !in_dram(address) || address > 0x0c000000u - sizeof query_tag)
        return 0;
    for (uint32_t i = 0; i < sizeof query_tag - 1u; i++)
        if (!tag[i] || tag[i] != query_tag[i])
            return 0;
    return 1;
}

int aap_chain_function_abs(uint32_t func, void *hook, void *tramp,
                           const void *stock, int stock_size,
                           aap_hook_prepare_fn prepare, void *context)
{
    volatile uint32_t *words = (volatile uint32_t *)(uintptr_t)func;
    uint32_t current_target;

    if (!prepare || (func & 3u) || ((uintptr_t)tramp & 3u) ||
        stock_size < 8 || (stock_size & 3))
        return 0;
    if (memcmp((const void *)(uintptr_t)func, stock, (size_t)stock_size) == 0) {
        prepare((void *)((uintptr_t)tramp | 1u), 0, context);
        __sync_synchronize();
        return hb_silver_patch_function_abs_stock(func, hook, tramp, stock, stock_size) != 0;
    }

    /* Only follow the SDK's absolute-jump encoding; unknown patches stay untouched. */
    if (words[0] != 0xf000f8dfu)
        return 0;
    current_target = words[1];
    if (!(current_target & 1u) || !in_dram(current_target & ~1u) ||
        current_target == (((uint32_t)(uintptr_t)hook) | 1u))
        return 0;

    prepare((void *)(uintptr_t)current_target, 1, context);
    __sync_synchronize();
    if (!__sync_bool_compare_and_swap(&words[1], current_target,
                                      ((uint32_t)(uintptr_t)hook) | 1u))
        return 0;
    hb_icache_invalidate(func, 8u);
    return 1;
}

static void aap_trace_proxy(const char *tag, uint32_t service_id, uint32_t result_address)
{
    if (s_active && service_id == HB_EXTENSION_AAP_SERVICE && tag_matches(tag) &&
        result_address && !(result_address & 3u) && in_dram(result_address) &&
        result_address <= 0x0c000000u - sizeof(hb_extension_query_result_t)) {
        hb_extension_query_result_t *result =
            (hb_extension_query_result_t *)(uintptr_t)result_address;
        result->magic = HB_EXTENSION_QUERY_MAGIC;
        result->abi = HB_EXTENSION_QUERY_ABI;
        result->size = sizeof *result;
        result->service = (uint32_t)(uintptr_t)s_service_state;
        return;
    }
    if (s_previous_trace)
        s_previous_trace(tag, service_id, result_address);
}

__attribute__((section(".text.entry"), used, noinline))
void payload_entry(void *image_base, uint32_t image_span, uint32_t resident_version)
{
    const char *volatile marker = aap_extension_marker_ref;
    hb_shared_t *shared;
    hb_aap_state_t *legacy = 0;
    void *existing_service = 0;
    int legacy_status;

    (void)marker;
    aap_original_entry(image_base, image_span, resident_version);

    shared = find_shared(image_base, image_span);
    if (!shared || !shared->trace)
        return;

    hb_shared = shared;
    if (hb_extension_query(shared, HB_EXTENSION_AAP_SERVICE, &existing_service))
        return;
    legacy_status = find_legacy_aap(image_base, image_span, shared, &legacy);
    /* An unknown layout may already own a transport. */
    if (legacy_status != 1)
        return;
    s_previous_trace = shared->trace;
    s_service_state = legacy;
    s_active = 1u;
    __sync_synchronize();
    if (!__sync_bool_compare_and_swap(&shared->trace, s_previous_trace, aap_trace_proxy))
        s_active = 0;
}

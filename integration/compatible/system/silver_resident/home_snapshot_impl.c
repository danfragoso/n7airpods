#include "home_snapshot_impl.h"
#include "hb_heap.h"
#include "hb_home_snapshot.h"
#include "hb_sdk.h"
#include "hb_silver_res.h"
#include "hb_silver_uitask.h"

typedef int (*home_plist_method_fn)(void *model);

static home_snapshot_state_t *s_snapshot_state;
static void (*s_postpone_release)(void);
static const char *(*s_registered_id)(uint32_t index);
static uint8_t s_home_plist_probe_attempted;
static uint8_t s_home_plist_probes_ready;
static home_plist_method_fn s_home_plist_save_original;
static home_plist_method_fn s_home_plist_load_original;

static int hb_home_apply_snapshot(uint32_t snapshot_id, int startup);

int hb_home_snapshot_configure(home_snapshot_state_t *state,
                               void (*postpone_release)(void),
                               const char *(*registered_id)(uint32_t index))
{
    if (!state || !postpone_release || !registered_id || s_snapshot_state)
        return 0;
    s_snapshot_state = state;
    s_postpone_release = postpone_release;
    s_registered_id = registered_id;
    return 1;
}

/* The plist methods live on the Home model vtable, not the controller vtable. */
#define HOME_MODEL_VTABLE          0x087e8904u
#define HOME_MODEL_GETTER          0x084084b4u
#define HOME_MODEL_SAVE_SLOT       0x170u
#define HOME_MODEL_LOAD_SLOT       0x174u
#define HOME_MODEL_LOOKUP_SLOT     0x090u
#define HOME_MODEL_REBUILD_SLOT    0x0b8u
#define HOME_MODEL_SAVE_ORIGINAL   0x08499381u
#define HOME_MODEL_LOAD_ORIGINAL   0x084997f5u
#define HOME_MODEL_LOOKUP_ORIGINAL 0x084b3027u
#define HOME_MODEL_REBUILD_ORIGINAL 0x0849a259u
#define HOME_MODEL_PER_PAGE        0x084b2fe8u
#define HOME_ICONSTATE_PATH        "/iPod_Control/Device/IconState.plist"
#define HOME_SNAPSHOT_MAX_ITEMS    128u

__attribute__((section(".text.hook"), used, noinline))
static int hb_home_plist_save_probe(void *model)
{
    uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0) & ~1u;
    if (s_home_plist_probes_ready && s_snapshot_state->write_suppressed) {
        /* A busy UI can keep postponing the timer, or never construct it. */
        if (home_snapshot_release_delay(s_snapshot_state)) {
            hb_trace_log("PLTSKIP ", caller, 1u);
            s_postpone_release();
            return 1;
        }
        s_snapshot_state->write_suppressed = 0;
    }
    int result = s_home_plist_save_original(model);
    hb_trace_log("PLTSAVE ", caller, (uint32_t)result);
    return result;
}

__attribute__((section(".text.hook"), used, noinline))
static int hb_home_plist_load_probe(void *model)
{
    uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0) & ~1u;
    int result = s_home_plist_load_original(model);
    hb_trace_log("PLTLOAD ", caller, (uint32_t)result);
    return result;
}

int hb_home_plist_probes_install(void)
{
    volatile uint32_t *save_slot = (volatile uint32_t *)(uintptr_t)
        (HOME_MODEL_VTABLE + HOME_MODEL_SAVE_SLOT);
    volatile uint32_t *load_slot = (volatile uint32_t *)(uintptr_t)
        (HOME_MODEL_VTABLE + HOME_MODEL_LOAD_SLOT);
    uint32_t save_original, load_original, save_hook, load_hook;

    if (s_home_plist_probe_attempted)
        return s_home_plist_probes_ready;
    s_home_plist_probe_attempted = 1;
    if (!s_snapshot_state || !s_postpone_release) {
        hb_trace_log("PLSTCONF", 0, 0);
        return 0;
    }

    save_original = *save_slot;
    load_original = *load_slot;
    if (save_original != HOME_MODEL_SAVE_ORIGINAL ||
        load_original != HOME_MODEL_LOAD_ORIGINAL) {
        hb_trace_log("PLSTOCK ", save_original, load_original);
        return 0;
    }

    s_home_plist_save_original = (home_plist_method_fn)(uintptr_t)save_original;
    s_home_plist_load_original = (home_plist_method_fn)(uintptr_t)load_original;
    save_hook = (uint32_t)(uintptr_t)&hb_home_plist_save_probe | 1u;
    load_hook = (uint32_t)(uintptr_t)&hb_home_plist_load_probe | 1u;
    __sync_synchronize();
    if (!__sync_bool_compare_and_swap(save_slot, save_original, save_hook)) {
        hb_trace_log("PLTSLOT ", *save_slot, save_original);
        return 0;
    }
    hb_icache_invalidate(HOME_MODEL_VTABLE, HOME_MODEL_SAVE_SLOT + 8u);
    if (!__sync_bool_compare_and_swap(load_slot, load_original, load_hook)) {
        uint32_t current_load = *load_slot;
        if (__sync_bool_compare_and_swap(save_slot, save_hook, save_original))
            hb_icache_invalidate(HOME_MODEL_VTABLE, HOME_MODEL_SAVE_SLOT + 8u);
        hb_trace_log("PLTSLOT ", current_load, load_original);
        return 0;
    }

    hb_icache_invalidate(HOME_MODEL_VTABLE, HOME_MODEL_LOAD_SLOT + 8u);
    s_home_plist_probes_ready = 1;
    hb_trace_log("PLSTHOOK", HOME_MODEL_VTABLE,
                 (HOME_MODEL_SAVE_SLOT << 16) | HOME_MODEL_LOAD_SLOT);
    return 1;
}

static int hb_home_find_xml_marker(const uint8_t *xml, uint32_t size,
                                   uint32_t from, const char *marker,
                                   uint32_t marker_size, uint32_t *found)
{
    if (!xml || !marker || from > size || marker_size > size - from)
        return 0;
    for (uint32_t i = from; i <= size - marker_size; i++) {
        uint32_t j = 0;
        while (j < marker_size && xml[i + j] == (uint8_t)marker[j])
            j++;
        if (j == marker_size) {
            *found = i;
            return 1;
        }
    }
    return 0;
}

static int hb_home_first_two_icon_ids(const uint8_t *xml, uint32_t size,
                                      const uint8_t **first, uint32_t *first_size,
                                      const uint8_t **second, uint32_t *second_size)
{
    static const char list_key[] = "<key>sbIconList</key>";
    static const char open_string[] = "<string>";
    static const char close_string[] = "</string>";
    uint32_t key_pos, open_pos, close_pos;
    uint32_t pos, *lengths[2] = {first_size, second_size};
    const uint8_t **items[2] = {first, second};

    if (!hb_home_find_xml_marker(xml, size, 0, list_key,
                                 sizeof list_key - 1u, &key_pos))
        return 0;
    pos = key_pos + sizeof list_key - 1u;
    for (uint32_t i = 0; i < 2u; i++) {
        if (!hb_home_find_xml_marker(xml, size, pos, open_string,
                                     sizeof open_string - 1u, &open_pos))
            return 0;
        open_pos += sizeof open_string - 1u;
        if (!hb_home_find_xml_marker(xml, size, open_pos, close_string,
                                     sizeof close_string - 1u, &close_pos))
            return 0;
        *items[i] = xml + open_pos;
        *lengths[i] = close_pos - open_pos;
        pos = close_pos + sizeof close_string - 1u;
    }
    return 1;
}

static int hb_home_snapshot_order_matches(const uint8_t *snapshot,
                                         uint32_t snapshot_size,
                                         const uint8_t *serialized,
                                         uint32_t serialized_size,
                                         const uint8_t **actual_first,
                                         uint32_t *actual_first_size,
                                         const uint8_t **actual_second,
                                         uint32_t *actual_second_size)
{
    const uint8_t *expected[2], *actual[2];
    uint32_t expected_size[2], actual_size[2];

    if (!hb_home_first_two_icon_ids(snapshot, snapshot_size,
                                    &expected[0], &expected_size[0],
                                    &expected[1], &expected_size[1]) ||
        !hb_home_first_two_icon_ids(serialized, serialized_size,
                                    &actual[0], &actual_size[0],
                                    &actual[1], &actual_size[1]))
        return -1;
    *actual_first = actual[0];
    *actual_first_size = actual_size[0];
    *actual_second = actual[1];
    *actual_second_size = actual_size[1];
    for (uint32_t i = 0; i < 2u; i++) {
        if (expected_size[i] != actual_size[i])
            return 0;
        for (uint32_t j = 0; j < expected_size[i]; j++) {
            if (expected[i][j] != actual[i][j])
                return 0;
        }
    }
    return 1;
}

static uint32_t hb_home_icon_id_prefix(const uint8_t *id, uint32_t size)
{
    uint32_t value = 0;
    for (uint32_t i = 0; i < size && i < 4u; i++)
        value |= (uint32_t)id[i] << (i * 8u);
    return value;
}

static uint32_t hb_home_model_lookup_id(void *model, const uint8_t *id,
                                       uint32_t id_size)
{
    typedef void *(*string_ctor_fn)(void *, const char *, void *);
    typedef uint32_t (*lookup_fn)(void *, void *);
    uint8_t id_object[32] = {0};
    char id_text[64];
    uint32_t extra = 0;
    uint32_t *vtable;
    void *string;

    if (!model || !id || id_size == 0u || id_size >= sizeof id_text)
        return 0;
    vtable = *(uint32_t **)model;
    if (!vtable[HOME_MODEL_LOOKUP_SLOT / 4u])
        return 0;
    for (uint32_t i = 0; i < id_size; i++)
        id_text[i] = (char)id[i];
    id_text[id_size] = '\0';
    string = ((string_ctor_fn)(uintptr_t)(0x0842d8bcu | 1u))(
        id_object, id_text, &extra);
    if (!string)
        return 0;
    return ((lookup_fn)(uintptr_t)(vtable[HOME_MODEL_LOOKUP_SLOT / 4u] | 1u))(
        model, string);
}

static int hb_home_snapshot_lookup(void *model, const char *id, uint32_t length)
{
    return hb_home_model_lookup_id(model, (const uint8_t *)id, length) != 0u;
}

static const char *hb_home_snapshot_catalog(void *model, uint32_t index)
{
    (void)model;
    return s_registered_id(index);
}

static int hb_home_snapshot_model_supported(void *model)
{
    uint32_t *vtable;
    if (!model || *(uint32_t *)model != HOME_MODEL_VTABLE)
        return 0;
    vtable = *(uint32_t **)model;
    return vtable[HOME_MODEL_LOOKUP_SLOT / 4u] == HOME_MODEL_LOOKUP_ORIGINAL &&
           vtable[HOME_MODEL_REBUILD_SLOT / 4u] == HOME_MODEL_REBUILD_ORIGINAL;
}

static uint32_t hb_home_snapshot_prepare_layout(
    const uint8_t *source, uint32_t source_size, int is_order,
    const uint8_t *current, uint32_t current_size, void *model,
    uint32_t per_page, uint8_t **out)
{
    const uint8_t *snapshot = source;
    uint32_t snapshot_size = source_size, merged_size = 0;
    uint8_t *legacy = 0, *merged = 0;

    if (out) *out = 0;
    if (is_order) {
        snapshot_size = hb_home_snapshot_xml_from_order(
            current, current_size, (const char *)source, source_size,
            per_page, 0, 0);
        if (!snapshot_size || snapshot_size > HOME_SNAPSHOT_MAX_SIZE)
            goto done;
        legacy = (uint8_t *)hb_os_alloc(snapshot_size);
        if (!legacy ||
            hb_home_snapshot_xml_from_order(
                current, current_size, (const char *)source, source_size,
                per_page, legacy, snapshot_size) != snapshot_size)
            goto done;
        snapshot = legacy;
    }
    merged_size = hb_home_snapshot_xml_reconcile(
        snapshot, snapshot_size, current, current_size,
        hb_home_snapshot_lookup, model, per_page, hb_home_snapshot_catalog, 0, 0);
    if (!merged_size || merged_size > HOME_SNAPSHOT_MAX_SIZE) {
        merged_size = 0;
        goto done;
    }
    if (out) {
        merged = (uint8_t *)hb_os_alloc(merged_size);
        if (!merged ||
            hb_home_snapshot_xml_reconcile(
                snapshot, snapshot_size, current, current_size,
                hb_home_snapshot_lookup, model, per_page, hb_home_snapshot_catalog,
                merged, merged_size) != merged_size) {
            merged_size = 0;
            goto done;
        }
        *out = merged;
        merged = 0;
    }
done:
    if (merged) hb_os_free(merged);
    if (legacy) hb_os_free(legacy);
    return merged_size;
}

int hb_home_snapshot_validate_id(uint32_t snapshot_id)
{
    typedef void *(*model_getter_fn)(void);
    typedef int (*home_per_page_fn)(void *);
    char path[HOME_SNAPSHOT_PATH_SIZE];
    uint32_t size, current_size, merged_size = 0;
    uint8_t *xml, *current;
    void *model;
    int per_page, is_order;

    if (!snapshot_id || snapshot_id > 99u)
        return 0;
    size = home_snapshot_source(snapshot_id, path, &is_order);
    current_size = hb_fs_size(HOME_ICONSTATE_PATH);
    if (!size || size > HOME_SNAPSHOT_MAX_SIZE ||
        !current_size || current_size > HOME_SNAPSHOT_MAX_SIZE)
        return 0;
    xml = (uint8_t *)hb_os_alloc(size);
    current = (uint8_t *)hb_os_alloc(current_size);
    if (!xml || !current) {
        if (xml) hb_os_free(xml);
        if (current) hb_os_free(current);
        return 0;
    }
    model = ((model_getter_fn)(uintptr_t)(HOME_MODEL_GETTER | 1u))();
    if (s_home_plist_probes_ready && hb_home_snapshot_model_supported(model) &&
        hb_fs_read(path, xml, size) == size &&
        hb_fs_read(HOME_ICONSTATE_PATH, current, current_size) == current_size) {
        per_page = ((home_per_page_fn)(uintptr_t)(HOME_MODEL_PER_PAGE | 1u))(model);
        if (per_page > 0)
            merged_size = hb_home_snapshot_prepare_layout(
                xml, size, is_order, current, current_size, model,
                (uint32_t)per_page, 0);
    }
    hb_os_free(current);
    hb_os_free(xml);
    return merged_size > 0 && merged_size <= HOME_SNAPSHOT_MAX_SIZE;
}

int hb_home_snapshot_restore_now(uint32_t snapshot_id)
{
    if (!hb_home_apply_snapshot(snapshot_id, 0))
        return 0;
    /* Home's view may not exist while the app is in front. Retry the user's
     * selection on return, replacing any still-settling startup selection. */
    s_snapshot_state->id = snapshot_id;
    s_snapshot_state->started_ms = hb_time_uptime_ms();
    s_snapshot_state->active = 1;
    s_snapshot_state->write_suppressed = 1;
    s_snapshot_state->applied = 1;
    s_snapshot_state->view_retry_pending = 1;
    s_snapshot_state->view_retry_count = 0;
    s_postpone_release();
    return 1;
}

static int hb_home_clear_saved_icon_pages(void *model, uint32_t *page_count)
{
    typedef void (*page_vector_destroy_fn)(void *);
    uint32_t *pages = (uint32_t *)((uint8_t *)model + 0x88u);
    uintptr_t begin = pages[0], end = pages[1], capacity = pages[2];

    if (end < begin || capacity < end || (end - begin) % 12u != 0u)
        return 0;
    *page_count = (uint32_t)((end - begin) / 12u);
    for (uintptr_t page = begin; page < end; page += 12u)
        ((page_vector_destroy_fn)(uintptr_t)(0x08426ae8u | 1u))((void *)page);
    pages[1] = (uint32_t)begin;
    return 1;
}

static int hb_home_apply_snapshot(uint32_t snapshot_id, int startup)
{
    typedef void *(*model_getter_fn)(void);
    typedef void (*home_rebuild_fn)(void *, void *);
    typedef int (*home_per_page_fn)(void *);
    uint32_t snapshot_size, current_size, snapshot_read, current_read;
    uint32_t serialized_size = 0, serialized_read, cleared_pages;
    uint32_t merged_size;
    char snapshot_path[HOME_SNAPSHOT_PATH_SIZE];
    uint8_t *snapshot = 0, *current = 0, *serialized = 0, *merged = 0;
    void *model;
    int load_result, rollback_write, rollback_load, reload_status, per_page, is_order;
    int result = 0;
    int model_order_status = -1;
    int first_two_status = -1;
    uint32_t *vtable;
    const uint8_t *actual_first = 0, *actual_second = 0;
    uint32_t actual_first_size = 0, actual_second_size = 0;
    const uint8_t *expected_first, *expected_second;
    uint32_t expected_first_size, expected_second_size;

    if (startup && !s_snapshot_state->active)
        return 0;

    snapshot_size = home_snapshot_source(snapshot_id, snapshot_path, &is_order);
    current_size = hb_fs_size(HOME_ICONSTATE_PATH);
    if (snapshot_size == 0u || snapshot_size > HOME_SNAPSHOT_MAX_SIZE ||
        current_size == 0u || current_size > HOME_SNAPSHOT_MAX_SIZE) {
        hb_trace_log("SNAPSIZ!", snapshot_size, current_size);
        goto failed;
    }

    snapshot = (uint8_t *)hb_os_alloc(snapshot_size);
    current = (uint8_t *)hb_os_alloc(current_size);
    if (!snapshot || !current) {
        hb_trace_log("SNAPMEM!", snapshot_size, current_size);
        goto failed;
    }

    snapshot_read = hb_fs_read(snapshot_path, snapshot, snapshot_size);
    current_read = hb_fs_read(HOME_ICONSTATE_PATH, current, current_size);
    if (snapshot_read != snapshot_size || current_read != current_size) {
        hb_trace_log("SNAPREAD", snapshot_read, current_read);
        goto failed;
    }

    model = ((model_getter_fn)(uintptr_t)(HOME_MODEL_GETTER | 1u))();
    if (!hb_home_snapshot_model_supported(model) ||
        !s_home_plist_probes_ready) {
        hb_trace_log("SNAPMODL", (uint32_t)(uintptr_t)model,
                     s_home_plist_probes_ready);
        goto failed;
    }
    per_page = ((home_per_page_fn)(uintptr_t)(HOME_MODEL_PER_PAGE | 1u))(model);
    if (per_page <= 0 ||
        !(merged_size = hb_home_snapshot_prepare_layout(
              snapshot, snapshot_size, is_order, current, current_size,
              model, (uint32_t)per_page, &merged))) {
        hb_trace_log("SNAPID!!", snapshot_id, 0);
        goto failed;
    }
    hb_os_free(snapshot);
    snapshot = merged;
    merged = 0;
    snapshot_size = merged_size;
    vtable = *(uint32_t **)model;

    if (!hb_fs_write(HOME_ICONSTATE_PATH, snapshot, snapshot_size)) {
        rollback_write = hb_fs_write(HOME_ICONSTATE_PATH, current, current_size);
        hb_trace_log("SNAPWRT!", snapshot_size, (uint32_t)rollback_write);
        goto failed;
    }

    if (!hb_home_clear_saved_icon_pages(model, &cleared_pages)) {
        rollback_write = hb_fs_write(HOME_ICONSTATE_PATH, current, current_size);
        hb_trace_log("SNAPCLER", (uint32_t)(uintptr_t)model,
                     (uint32_t)rollback_write);
        goto failed;
    }
    hb_trace_log("SNAPCLER", cleared_pages, 1);
    load_result = s_home_plist_load_original(model);
    hb_trace_log("SNAPLOAD", (uint32_t)load_result, snapshot_size);
    if (load_result != 1) {
        rollback_write = hb_fs_write(HOME_ICONSTATE_PATH, current, current_size);
        rollback_load = 0;
        if (rollback_write &&
            hb_home_clear_saved_icon_pages(model, &cleared_pages))
            rollback_load = s_home_plist_load_original(model);
        if (rollback_load == 1) {
            reload_status = hb_silver_home_reload_checked();
            hb_trace_log("SNAPVIEW", (uint32_t)reload_status,
                         snapshot_id);
        }
        hb_trace_log("SNAPROLL", (uint32_t)rollback_write,
                     (uint32_t)rollback_load);
        goto failed;
    }

    if (s_home_plist_save_original(model) == 1) {
        serialized_size = hb_fs_size(HOME_ICONSTATE_PATH);
        if (serialized_size > 0u && serialized_size <= HOME_SNAPSHOT_MAX_SIZE) {
            serialized = (uint8_t *)hb_os_alloc(serialized_size);
            if (serialized) {
                serialized_read = hb_fs_read(HOME_ICONSTATE_PATH, serialized,
                                              serialized_size);
                if (serialized_read == serialized_size) {
                    model_order_status = hb_home_snapshot_xml_same_order(
                        snapshot, snapshot_size, serialized, serialized_size);
                    first_two_status = hb_home_snapshot_order_matches(
                        snapshot, snapshot_size, serialized, serialized_size,
                        &actual_first, &actual_first_size,
                        &actual_second, &actual_second_size);
                }
            }
        }
    }
    if (model_order_status != 1) {
        rollback_write = hb_fs_write(HOME_ICONSTATE_PATH, current, current_size);
        rollback_load = 0;
        if (rollback_write &&
            hb_home_clear_saved_icon_pages(model, &cleared_pages))
            rollback_load = s_home_plist_load_original(model);
        if (rollback_load == 1) {
            reload_status = hb_silver_home_reload_checked();
            hb_trace_log("SNAPVIEW", (uint32_t)reload_status,
                         snapshot_id);
        }
        hb_trace_log("SNAPORDR", (uint32_t)model_order_status, serialized_size);
        hb_trace_log("SNAPROLL", (uint32_t)rollback_write,
                     (uint32_t)rollback_load);
        goto failed;
    }
    if (!hb_fs_write(HOME_ICONSTATE_PATH, snapshot, snapshot_size)) {
        rollback_write = hb_fs_write(HOME_ICONSTATE_PATH, current, current_size);
        rollback_load = 0;
        if (rollback_write &&
            hb_home_clear_saved_icon_pages(model, &cleared_pages))
            rollback_load = s_home_plist_load_original(model);
        hb_trace_log("SNAPWRT!", snapshot_size, (uint32_t)rollback_write);
        goto failed;
    }
    hb_trace_log("SNAPORDR", (uint32_t)model_order_status, serialized_size);
    if (first_two_status >= 0) {
        hb_trace_log("SNAPID1 ", hb_home_icon_id_prefix(
                         actual_first, actual_first_size), actual_first_size);
        hb_trace_log("SNAPID2 ", hb_home_icon_id_prefix(
                         actual_second, actual_second_size), actual_second_size);
    }
    if (hb_home_first_two_icon_ids(snapshot, snapshot_size,
                                   &expected_first, &expected_first_size,
                                   &expected_second, &expected_second_size)) {
        hb_trace_log("SNAPFIND",
                     hb_home_model_lookup_id(model, expected_first,
                                             expected_first_size),
                     hb_home_model_lookup_id(model, expected_second,
                                             expected_second_size));
    }
    ((home_rebuild_fn)(uintptr_t)
        (vtable[HOME_MODEL_REBUILD_SLOT / 4u] | 1u))(
            model, (uint8_t *)model + 0x88u);
    hb_trace_log("SNAPLIVE", snapshot_id, 1u);
    reload_status = hb_silver_home_reload_checked();
    if (startup && reload_status == 2) {
        s_snapshot_state->view_retry_pending = 0;
        s_snapshot_state->view_retry_count = 0;
    } else if (startup) {
        s_snapshot_state->view_retry_pending = 1;
    }
    hb_trace_log("SNAPVIEW", (uint32_t)reload_status, snapshot_id);
    if (startup)
        s_snapshot_state->applied = 1;
    result = 1;
    hb_trace_log("SNAPAPLY", snapshot_id, snapshot_size);
    goto cleanup;

failed:
    if (startup)
        home_snapshot_cancel(s_snapshot_state);
cleanup:
    if (current)
        hb_os_free(current);
    if (serialized)
        hb_os_free(serialized);
    if (merged)
        hb_os_free(merged);
    if (snapshot)
        hb_os_free(snapshot);
    return result;
}

void hb_home_apply_pending_snapshot(void)
{
    home_snapshot_state_t *state = s_snapshot_state;
    if (!state->active)
        return;
    if (!state->applied) {
        (void)hb_home_apply_snapshot(state->id, 1);
        return;
    }
    /* The model and plist are already committed. Refresh just the view,
     * without rereading a possibly removed snapshot or overwriting edits. */
    if (!state->view_retry_pending)
        return;
    if (state->view_retry_count < HOME_SNAPSHOT_VIEW_RETRY_MAX) {
        state->view_retry_count++;
        int status = hb_silver_home_reload_checked();
        hb_trace_log("SNAPVIEW", (uint32_t)status, state->id);
        if (status == 2) {
            state->view_retry_pending = 0;
            return;
        }
    }
    if (state->view_retry_count >= HOME_SNAPSHOT_VIEW_RETRY_MAX) {
        hb_trace_log("SNAPSTOP", state->id, state->view_retry_count);
        home_snapshot_release_after_quiet(state);
    }
}



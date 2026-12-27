#include "home_snapshot_lifecycle.h"
#include "hb_sdk.h"

#define HOME_RESTORE_REQUEST_PATH  "/Data/HomeSnapshots/restore-request.txt"
#define HOME_DEFAULT_SNAPSHOT_PATH "/Data/HomeSnapshots/default.txt"

uint32_t home_snapshot_release_delay(const home_snapshot_state_t *state)
{
    uint32_t elapsed = hb_time_uptime_ms() - state->started_ms;
    uint32_t delay = state->view_retry_pending ? HOME_SNAPSHOT_VIEW_RETRY_MS : HOME_SNAPSHOT_QUIET_MS;
    if (elapsed >= HOME_SNAPSHOT_MAX_HOLD_MS)
        return 0;
    uint32_t remaining = HOME_SNAPSHOT_MAX_HOLD_MS - elapsed;
    return delay < remaining ? delay : remaining;
}

static int parse_id(const char *text, uint32_t size, uint32_t *snapshot_id)
{
    if ((size != 4u && size != 5u) || text[0] != 'S' ||
        text[1] < '0' || text[1] > '9' ||
        text[2] < '0' || text[2] > '9' ||
        text[3] < '0' || text[3] > '9' ||
        (size == 5u && text[4] != '\n'))
        return 0;
    *snapshot_id = (uint32_t)(text[1] - '0') * 100u +
                   (uint32_t)(text[2] - '0') * 10u +
                   (uint32_t)(text[3] - '0');
    return *snapshot_id > 0u && *snapshot_id <= 99u;
}

void home_snapshot_make_path(uint32_t snapshot_id, char path[HOME_SNAPSHOT_PATH_SIZE])
{
    static const char prefix[] = "/Data/HomeSnapshots/S";
    static const char suffix[] = "/IconState.plist";
    uint32_t at = 0;

    while (prefix[at]) {
        path[at] = prefix[at];
        at++;
    }
    path[at++] = (char)('0' + (snapshot_id / 100u) % 10u);
    path[at++] = (char)('0' + (snapshot_id / 10u) % 10u);
    path[at++] = (char)('0' + snapshot_id % 10u);
    for (uint32_t i = 0; i < sizeof suffix; i++)
        path[at++] = suffix[i];
}

uint32_t home_snapshot_source(uint32_t snapshot_id,
                              char path[HOME_SNAPSHOT_PATH_SIZE], int *is_order)
{
    static const char suffix[] = "order.txt";
    uint32_t at = 0;
    home_snapshot_make_path(snapshot_id, path);
    *is_order = 0;
    if (hb_fs_exists(path))
        return hb_fs_size(path);
    while (path[at]) at++;
    while (at && path[at - 1u] != '/') at--;
    for (uint32_t i = 0; i < sizeof suffix; i++)
        path[at + i] = suffix[i];
    *is_order = 1;
    return hb_fs_size(path);
}

static int set_pending(home_snapshot_state_t *state, uint32_t snapshot_id,
                       int request_pending)
{
    char path[HOME_SNAPSHOT_PATH_SIZE];
    uint32_t size;
    int is_order;

    size = home_snapshot_source(snapshot_id, path, &is_order);
    if (size == 0u || size > HOME_SNAPSHOT_MAX_SIZE) {
        hb_trace_log("SNAPSIZ!", snapshot_id, size);
        return 0;
    }
    state->id = snapshot_id;
    state->started_ms = hb_time_uptime_ms();
    state->active = 1;
    state->write_suppressed = 1;
    state->request_pending = (uint8_t)(request_pending != 0);
    hb_trace_log("SNAPARM ", snapshot_id, size);
    return 1;
}

void home_snapshot_prepare(home_snapshot_state_t *state)
{
    char request[6] = {0}, default_id[6] = {0};
    uint32_t request_size, default_size, snapshot_id;

    if (state->checked)
        return;
    state->checked = 1;
    request_size = hb_fs_read(HOME_RESTORE_REQUEST_PATH, request,
                              sizeof request);
    if (request_size == 5u && request[0] == 'D' && request[1] == 'O' &&
        request[2] == 'N' && request[3] == 'E' && request[4] == '\n') {
        request_size = 0;
    } else if (request_size &&
               !parse_id(request, request_size, &snapshot_id)) {
        hb_trace_log("SNAPBAD!", request_size, 0);
        request_size = 0;
    }
    if (request_size && parse_id(request, request_size, &snapshot_id) &&
        set_pending(state, snapshot_id, 1))
        return;

    default_size = hb_fs_read(HOME_DEFAULT_SNAPSHOT_PATH, default_id,
                              sizeof default_id);
    if (default_size && parse_id(default_id, default_size, &snapshot_id)) {
        (void)set_pending(state, snapshot_id, 0);
    } else if (default_size) {
        hb_trace_log("SNAPDEF!", default_size, 0);
    }
}

void home_snapshot_cancel(home_snapshot_state_t *state)
{
    /* Keep the startup check latched. A later restore starts a fresh attempt. */
    *state = (home_snapshot_state_t){ .checked = state->checked };
}

void home_snapshot_release_after_quiet(home_snapshot_state_t *state)
{
    static const char completed[] = "DONE\n";
    char verify[sizeof completed];
    uint32_t verify_size;

    uint32_t id = state->id;
    int applied = state->active && state->applied;
    int acknowledge = state->request_pending;
    /* Even failed marker I/O must leave ordinary Home saves enabled. */
    home_snapshot_cancel(state);
    if (!applied)
        return;
    if (acknowledge) {
        if (!hb_fs_write(HOME_RESTORE_REQUEST_PATH, completed,
                         sizeof completed - 1u)) {
            hb_trace_log("SNAPERR!", id, 0);
            return;
        }
        verify_size = hb_fs_read(HOME_RESTORE_REQUEST_PATH, verify, sizeof verify);
        if (verify_size != sizeof completed - 1u ||
            verify[0] != 'D' || verify[1] != 'O' || verify[2] != 'N' ||
            verify[3] != 'E' || verify[4] != '\n') {
            hb_trace_log("SNAPERR!", id, verify_size);
            return;
        }
    }
    hb_trace_log("SNAPDONE", id, 0);
}

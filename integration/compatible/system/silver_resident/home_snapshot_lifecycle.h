#ifndef HOME_SNAPSHOT_LIFECYCLE_H
#define HOME_SNAPSHOT_LIFECYCLE_H

#include "home_snapshot_state.h"

#define HOME_SNAPSHOT_MAX_SIZE (64u * 1024u)
#define HOME_SNAPSHOT_PATH_SIZE 64u
#define HOME_SNAPSHOT_VIEW_RETRY_MAX 20u
#define HOME_SNAPSHOT_VIEW_RETRY_MS 500u
#define HOME_SNAPSHOT_QUIET_MS 30000u
#define HOME_SNAPSHOT_MAX_HOLD_MS \
    (HOME_SNAPSHOT_VIEW_RETRY_MAX * HOME_SNAPSHOT_VIEW_RETRY_MS + HOME_SNAPSHOT_QUIET_MS)

void home_snapshot_make_path(uint32_t snapshot_id, char path[HOME_SNAPSHOT_PATH_SIZE]);
uint32_t home_snapshot_source(uint32_t snapshot_id,
                              char path[HOME_SNAPSHOT_PATH_SIZE], int *is_order);
void home_snapshot_prepare(home_snapshot_state_t *state);
void home_snapshot_cancel(home_snapshot_state_t *state);
void home_snapshot_release_after_quiet(home_snapshot_state_t *state);
uint32_t home_snapshot_release_delay(const home_snapshot_state_t *state);

#endif

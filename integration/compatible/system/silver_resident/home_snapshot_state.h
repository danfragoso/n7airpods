#ifndef HOME_SNAPSHOT_STATE_H
#define HOME_SNAPSHOT_STATE_H

#include <stdint.h>

typedef struct {
    uint32_t id;
    uint8_t checked;
    uint8_t active;
    uint8_t write_suppressed;
    uint8_t applied;
    uint8_t request_pending;
    uint8_t release_pending;
    uint8_t view_retry_pending;
    uint8_t view_retry_count;
    uint32_t started_ms;
} home_snapshot_state_t;

#endif

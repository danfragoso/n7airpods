#ifndef NANO_AIRPODS_VOLUME_SYNC_H
#define NANO_AIRPODS_VOLUME_SYNC_H

#include <stdint.h>
#include "avrcp_volume.h"

void aap_volume_sync_receiver_context(uint32_t receive_task);
void aap_volume_sync_set_response(uint32_t cid,
                                  const avrcp_absolute_volume_response_t *response);
uint32_t btlog_avrcp_set_absolute_volume_with_label(const uint8_t peer[6],
                                                    uint8_t volume,
                                                    uint8_t *label_out);

#endif

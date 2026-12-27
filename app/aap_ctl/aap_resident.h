#ifndef AAP_RESIDENT_H
#define AAP_RESIDENT_H

#include "hb_shared.h"
#include "hb_extension.h"
#include "hb_aap_shared.h"

static inline hb_aap_state_t *aap_resident_transport(hb_shared_t *shared)
{
    void *service = 0;
    if (!hb_extension_query(shared, HB_EXTENSION_AAP_SERVICE, &service))
        return 0;
    hb_aap_state_t *state = (hb_aap_state_t *)service;
    if (!state || state->magic != HB_AAP_SHARED_MAGIC ||
        state->abi != HB_AAP_SHARED_ABI || state->size != sizeof(*state))
        return 0;
    return state;
}

#endif

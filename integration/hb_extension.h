#ifndef HB_EXTENSION_H
#define HB_EXTENSION_H

#include "hb_shared.h"

#define HB_EXTENSION_QUERY_TAG   "HBXQRY  "
#define HB_EXTENSION_QUERY_MAGIC 0x51584248u
#define HB_EXTENSION_QUERY_ABI   1u

#define HB_EXTENSION_AAP_SERVICE 0x41504141u
#define HB_EXTENSION_HOME_SNAPSHOT_SERVICE 0x50414e53u

typedef struct {
    uint32_t magic;
    uint32_t abi;
    uint32_t size;
    uint32_t service;
} hb_extension_query_result_t;

static inline int hb_extension_query_decode(const hb_extension_query_result_t *result,
                                            void **service)
{
    if (!result || !service || result->magic != HB_EXTENSION_QUERY_MAGIC ||
        result->abi != HB_EXTENSION_QUERY_ABI ||
        result->size < sizeof *result || !result->service)
        return 0;

    *service = (void *)(uintptr_t)result->service;
    return 1;
}

static inline int hb_extension_query(hb_shared_t *shared, uint32_t service_id,
                                     void **service)
{
    volatile hb_extension_query_result_t response = {0, 0, 0, 0};
    hb_extension_query_result_t result;

    if (!shared || shared->magic != HB_SHARED_MAGIC ||
        shared->version != HB_SHARED_VERSION || !shared->trace || !service)
        return 0;

    shared->trace(HB_EXTENSION_QUERY_TAG, service_id,
                  (uint32_t)(uintptr_t)&response);
    result.magic = response.magic;
    result.abi = response.abi;
    result.size = response.size;
    result.service = response.service;
    return hb_extension_query_decode(&result, service);
}

#endif

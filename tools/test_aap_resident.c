#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include "aap_resident.h"

int main(void)
{
    hb_shared_t shared = {0};
    hb_extension_query_result_t response = {
        HB_EXTENSION_QUERY_MAGIC, HB_EXTENSION_QUERY_ABI,
        sizeof response, 0x1234u
    };
    void *service = 0;

    _Static_assert(offsetof(hb_shared_t, trace) >=
                   offsetof(hb_shared_t, aux_block) + sizeof(shared.aux_block) + 4u,
                   "the extension query uses the stable shared trace prefix");
    assert(!aap_resident_transport(0));
    assert(!aap_resident_transport(&shared));
    shared.magic = HB_SHARED_MAGIC;
    shared.version = HB_SHARED_VERSION;
    assert(!aap_resident_transport(&shared));
    assert(hb_extension_query_decode(&response, &service));
    assert(service == (void *)(uintptr_t)0x1234u);
    response.magic = 0;
    assert(!hb_extension_query_decode(&response, &service));
    response.magic = HB_EXTENSION_QUERY_MAGIC;
    response.abi++;
    assert(!hb_extension_query_decode(&response, &service));
    response.abi--;
    response.size--;
    assert(!hb_extension_query_decode(&response, &service));
    response.size++;
    response.service = 0;
    assert(!hb_extension_query_decode(&response, &service));
    puts("AirPods extension query ABI: PASS");
    return 0;
}

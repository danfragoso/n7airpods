#ifndef AAP_RELAY_DIAG_H
#define AAP_RELAY_DIAG_H

#include <stdint.h>

#define AAP_DIAG_PEERS 8u

typedef struct {
    uint8_t address[AAP_DIAG_PEERS][6];
    unsigned count;
} aap_diag_peers_t;

typedef struct {
    uint8_t peer, first, second;
} aap_diag_entry_t;

static inline unsigned aap_diag_peer(aap_diag_peers_t *peers, const uint8_t *address)
{
    unsigned nonzero = 0;
    for (unsigned j = 0; j < 6; j++) nonzero |= address[j];
    if (!nonzero) return 0;
    for (unsigned i = 0; i < peers->count; i++) {
        unsigned j = 0;
        while (j < 6 && peers->address[i][j] == address[j]) j++;
        if (j == 6) return i + 1;
    }
    if (peers->count >= AAP_DIAG_PEERS) return 0;
    unsigned i = peers->count++;
    for (unsigned j = 0; j < 6; j++) peers->address[i][j] = address[j];
    return i + 1;
}

/* The labels are local to this diagnostic run. */
static inline int aap_diag_connected(aap_diag_peers_t *peers, const uint8_t *p,
                                     unsigned len, aap_diag_entry_t *out)
{
    if (!peers || !p || !out || len < 9 || p[4] != 0x2e || p[5] != 0) return -1;
    unsigned n = p[8];
    if (n > AAP_DIAG_PEERS || len < 9u + n * 8u) return -1;
    aap_diag_peers_t next = *peers;
    for (unsigned i = 0; i < n; i++) {
        const uint8_t *entry = p + 9u + i * 8u;
        out[i].peer = (uint8_t)aap_diag_peer(&next, entry);
        if (!out[i].peer) return -1;
        out[i].first = entry[6];
        out[i].second = entry[7];
    }
    *peers = next;
    return (int)n;
}

static inline int aap_diag_source(aap_diag_peers_t *peers, const uint8_t *p,
                                  unsigned len, aap_diag_entry_t *out)
{
    if (!peers || !p || !out || len < 13 || p[4] != 0x0e || p[5] != 0 || p[12] > 2)
        return -1;
    uint8_t address[6];
    for (unsigned i = 0; i < 6; i++) address[i] = p[11u - i];
    out->peer = (uint8_t)aap_diag_peer(peers, address);
    out->first = p[12];
    out->second = 0;
    if (!out->peer && p[12] != 0) return -1;
    return 0;
}

#endif

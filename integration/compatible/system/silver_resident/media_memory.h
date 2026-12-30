/* media_memory.h: lend idle media buffers to an app that is too big to load.
 *
 * At boot the firmware (39A10023) sets aside 18 buffers of 1.36 MB for reading music and video ahead,
 * 24 MB of the 42 MB heap, and most of them sit in a list of unused ones. An app like Themer needs 3.9 MB
 * in one piece, more than everything else leaves. When such an app does not fit, this returns to the heap the
 * fewest unused buffers that lie side by side and make room for it. They are removed the way the firmware's
 * own trim (0x081fd8f4) removes them, under its lock, but without that function's wait for streams to
 * drain, which stops playback and restarts the iPod if it takes over 20 s. Buffers in use are never touched.
 * They stay with the heap until the iPod restarts, so the next launch of the app needs no more. */
#ifndef MEDIA_MEMORY_H
#define MEDIA_MEMORY_H

#include <stdint.h>

#define MEDIA_POOL_PTR      0x08810810u
#define MEDIA_POOL_VTABLE   0x087a2c88u
#define MEDIA_BUF_VTABLE    0x087e8cf0u
#define MEDIA_LOCK          0x08406d85u     /* (uint32_t *token, pool) */
#define MEDIA_UNLOCK        0x08406d97u     /* (uint32_t *token)       */
#define MEDIA_IN_USE_MIN    0x084048afu     /* buffers the active streams require */
#define MEDIA_LIST_ERASE    0x080bca6du     /* (out, list, &node): unlink, destroy, free */
#define MEDIA_CHUNK         0x00153860u
#define MEDIA_BLOCK         (MEDIA_CHUNK + 8u)      /* with its heap header */
#define MEDIA_MAX           18u
#define MEDIA_KEEP          13u     /* never below this many in total ...  */
#define MEDIA_KEEP_FREE     4u      /* ... or this many unused             */

typedef struct media_node {
    uint32_t           owner;
    struct media_node *next, *prev;
    uint32_t          *buf;                 /* { vtable, { refs, memory, ... } * } */
} media_node_t;

typedef struct {
    uint32_t     vtable;
    media_node_t unused;                    /* +4: list head; `buf` is not used in it */
    uint32_t     unused_count;              /* +20 */
    uint32_t     other[11];
    uint32_t     chunk;                     /* +68 */
    uint32_t     count;                     /* +72 */
} media_pool_t;

/* Start of the best run of `want` side-by-side blocks in `at` (sorted), or -1. The shortest run that is long
 * enough is used, so longer ones remain for a bigger app. */
static int media_pick(const uint32_t *at, uint32_t n, uint32_t want)
{
    uint32_t i = 0, len, best_len = ~0u;
    int best = -1;
    while (i < n) {
        for (len = 1; i + len < n && at[i + len] - at[i + len - 1u] == MEDIA_BLOCK; len++) {}
        if (len >= want && len < best_len) {
            best = (int)i;
            best_len = len;
        }
        i += len;
    }
    return best;
}

/* Read the unused list into arrays sorted by address. 0 if anything looks unfamiliar. */
static uint32_t media_unused(media_pool_t *pool, uint32_t *at, media_node_t **node)
{
    media_node_t *n = pool->unused.next;
    uint32_t count = 0, i;
    for (; n != &pool->unused; n = n->next) {
        uint32_t mem;
        if (!n || count >= MEDIA_MAX || n->owner != pool->unused.owner || !n->buf || n->buf[0] != MEDIA_BUF_VTABLE)
            return 0;
        mem = ((uint32_t *)(uintptr_t)n->buf[1])[1];
        if ((((uint32_t *)(uintptr_t)mem)[-2] & ~3u) != MEDIA_BLOCK)
            return 0;
        for (i = count++; i && at[i - 1u] > mem; i--) {
            at[i] = at[i - 1u];
            node[i] = node[i - 1u];
        }
        at[i] = mem;
        node[i] = n;
    }
    return count == pool->unused_count ? count : 0;
}

/* Make a free stretch of at least `need` bytes. Returns the number of buffers given back. */
static uint32_t media_make_room(uint32_t need)
{
    media_pool_t *pool = *(media_pool_t **)(uintptr_t)MEDIA_POOL_PTR;
    uint32_t want = (need + 16u + MEDIA_BLOCK - 1u) / MEDIA_BLOCK;     /* 16: the block's own header, rounding */
    uint32_t at[MEDIA_MAX], unused, done = 0, token, out;
    media_node_t *node[MEDIA_MAX];
    int first;
    if (!pool || pool->vtable != MEDIA_POOL_VTABLE || pool->chunk != MEDIA_CHUNK)
        return 0;
    ((void (*)(uint32_t *, media_pool_t *))(uintptr_t)MEDIA_LOCK)(&token, pool);
    unused = media_unused(pool, at, node);
    if (unused >= want + MEDIA_KEEP_FREE && pool->count <= MEDIA_MAX && pool->count >= want + MEDIA_KEEP &&
        pool->count - want > ((uint32_t (*)(media_pool_t *))(uintptr_t)MEDIA_IN_USE_MIN)(pool) &&
        (first = media_pick(at, unused, want)) >= 0) {
        for (; done < want; done++) {
            ((void (*)(uint32_t *, media_node_t *, media_node_t **))(uintptr_t)MEDIA_LIST_ERASE)
                (&out, &pool->unused, &node[(uint32_t)first + done]);
            pool->count--;
        }
    }
    ((void (*)(uint32_t *))(uintptr_t)MEDIA_UNLOCK)(&token);
    hb_trace_log("MEDIAMEM", (unused << 16) | (want << 8) | done, need);
    return done;
}

#endif /* MEDIA_MEMORY_H */

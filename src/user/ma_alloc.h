#ifndef NYON_MA_ALLOC_H
#define NYON_MA_ALLOC_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define MA_ARENA_SIZE (4u << 20)

static uint8_t ma_arena[MA_ARENA_SIZE];
static uint32_t ma_arena_pos;

struct ma_alloc_hdr {
    uint32_t size;
    uint32_t magic;
};

#define MA_ALLOC_MAGIC 0x4d414c48u

static inline void *ma_arena_malloc(size_t sz) {
    sz = (sz + 15u) & ~15u;
    uint32_t need = (uint32_t)sz + sizeof(struct ma_alloc_hdr);
    if (ma_arena_pos + need > MA_ARENA_SIZE) return NULL;
    struct ma_alloc_hdr *h = (struct ma_alloc_hdr *)(ma_arena + ma_arena_pos);
    h->size = (uint32_t)sz;
    h->magic = MA_ALLOC_MAGIC;
    void *p = (void *)(h + 1);
    ma_arena_pos += need;
    return p;
}

static inline void *ma_arena_realloc(void *p, size_t sz) {
    if (!p) return ma_arena_malloc(sz);
    struct ma_alloc_hdr *h = (struct ma_alloc_hdr *)p - 1;
    if (h->magic != MA_ALLOC_MAGIC) return NULL;
    void *np = ma_arena_malloc(sz);
    if (!np) return NULL;
    size_t n = h->size < sz ? h->size : sz;
    memcpy(np, p, n);
    return np;
}

static inline void ma_arena_free(void *p) {
    (void)p;
}

#define MA_MALLOC(sz)        ma_arena_malloc(sz)
#define MA_REALLOC(p, sz)    ma_arena_realloc((p), (sz))
#define MA_FREE(p)           ma_arena_free((p))

#endif

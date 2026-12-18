/* arena.c — bump-pointer arena allocator (see arena.h). */

#include "arena.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARENA_DEFAULT_BLOCK 16384u
#define ARENA_ALIGN 16u

struct ArenaBlock {
    ArenaBlock *next;
    size_t cap;
    size_t used;
    unsigned char data[];
};

/* Align an absolute address up to ARENA_ALIGN and return the offset from
 * the block data base.  Using the absolute address keeps the alignment
 * guarantee independent of where the block header ends. */
static size_t align_offset(uintptr_t base)
{
    uintptr_t aligned = (base + (ARENA_ALIGN - 1)) & ~(uintptr_t)(ARENA_ALIGN - 1);
    return (size_t)(aligned - base);
}

void arena_init(Arena *a)
{
    if (!a) return;
    a->head = NULL;
    a->block_size = ARENA_DEFAULT_BLOCK;
    a->total = 0;
}

void arena_destroy(Arena *a)
{
    if (!a) return;
    ArenaBlock *b = a->head;
    while (b) {
        ArenaBlock *next = b->next;
        free(b);
        b = next;
    }
    a->head = NULL;
    a->block_size = 0;
    a->total = 0;
}

void *arena_alloc(Arena *a, size_t size)
{
    if (!a || size == 0) return NULL;
    if (size > SIZE_MAX - (ARENA_ALIGN - 1)) return NULL;
    if (a->block_size == 0) a->block_size = ARENA_DEFAULT_BLOCK;

    /* Try the current head block first. */
    if (a->head) {
        ArenaBlock *b = a->head;
        uintptr_t base = (uintptr_t)b->data;
        uintptr_t cur = base + b->used;
        uintptr_t aligned =
            (cur + (ARENA_ALIGN - 1)) & ~(uintptr_t)(ARENA_ALIGN - 1);
        size_t off = (size_t)(aligned - base);
        if (off <= b->cap && size <= b->cap - off) {
            size_t new_used = off + size;
            a->total += new_used - b->used;
            b->used = new_used;
            return (void *)(base + off);
        }
    }

    /* No room: allocate a fresh block.  Blocks are at least block_size;
     * an oversized request gets a dedicated block (plus alignment
     * slack) instead of wasting the previous block. */
    size_t cap = a->block_size;
    size_t need = size + (ARENA_ALIGN - 1);
    if (cap < need) cap = need;
    if (cap > SIZE_MAX - sizeof(ArenaBlock)) return NULL;

    ArenaBlock *b = malloc(sizeof(ArenaBlock) + cap);
    if (!b) return NULL;
    b->next = a->head;
    b->cap = cap;
    b->used = 0;

    uintptr_t base = (uintptr_t)b->data;
    size_t off = align_offset(base);
    b->used = off + size;
    a->total += b->used;
    a->head = b;
    return (void *)(base + off);
}

void *arena_alloc0(Arena *a, size_t size)
{
    void *p = arena_alloc(a, size);
    if (p) memset(p, 0, size);
    return p;
}

void *arena_realloc(Arena *a, void *ptr, size_t old_size, size_t new_size)
{
    if (!a) return NULL;
    if (new_size == 0) return NULL;
    if (!ptr) return arena_alloc(a, new_size);

    void *p = arena_alloc(a, new_size);
    if (!p) return NULL;
    size_t n = old_size < new_size ? old_size : new_size;
    if (n) memcpy(p, ptr, n);
    return p;
}

char *arena_strdup(Arena *a, const char *s)
{
    if (!a || !s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = arena_alloc(a, n);
    if (!p) return NULL;
    memcpy(p, s, n);
    return p;
}

char *arena_strndup(Arena *a, const char *s, size_t n)
{
    if (!a || !s) return NULL;
    size_t len = 0;
    while (len < n && s[len]) len++;
    char *p = arena_alloc(a, len + 1);
    if (!p) return NULL;
    if (len) memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

char *arena_printf(Arena *a, const char *fmt, ...)
{
    if (!a || !fmt) return NULL;

    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return NULL;
    }

    size_t size = (size_t)n + 1;
    char *buf = arena_alloc(a, size);
    if (!buf) {
        va_end(ap2);
        return NULL;
    }
    vsnprintf(buf, size, fmt, ap2);
    va_end(ap2);
    return buf;
}

size_t arena_bytes_used(const Arena *a)
{
    return a ? a->total : 0;
}

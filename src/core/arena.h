/* arena.h — bump-pointer arena allocator.
 *
 * Blocks are allocated on demand; every returned pointer is 16-byte
 * aligned.  Allocations are never individually freed: only the whole
 * arena is released with arena_destroy().
 */
#ifndef MBAR_CORE_ARENA_H
#define MBAR_CORE_ARENA_H

#include <stddef.h>

typedef struct ArenaBlock ArenaBlock;
typedef struct Arena {
    ArenaBlock *head;
    size_t block_size;
    size_t total;
} Arena;

void arena_init(Arena *a);              /* zeroed; block_size default 16384 */
void arena_destroy(Arena *a);           /* frees all blocks, resets to zero */
void *arena_alloc(Arena *a, size_t size);   /* 16-byte aligned, uninitialized; NULL on OOM/0 handled */
void *arena_alloc0(Arena *a, size_t size);  /* same, zeroed */
void *arena_realloc(Arena *a, void *ptr, size_t old_size, size_t new_size);
    /* allocate new_size in arena, copy min(old_size,new_size) bytes from ptr, return new pointer;
       if ptr==NULL behaves like arena_alloc; if new_size==0 returns NULL; old space is abandoned in arena */
char *arena_strdup(Arena *a, const char *s);
char *arena_strndup(Arena *a, const char *s, size_t n);
char *arena_printf(Arena *a, const char *fmt, ...); /* vsnprintf twice, arena-allocated; NULL on OOM */
size_t arena_bytes_used(const Arena *a); /* approximation: sum of block used bytes */

#endif /* MBAR_CORE_ARENA_H */

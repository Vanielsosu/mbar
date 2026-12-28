/* core/vec.h — overflow-checked dynamic array growth helpers. */
#ifndef CORE_VEC_H
#define CORE_VEC_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/* Grow `ptr` to hold at least `need` elements of `elem_size` bytes.
 * Updates `*cap` and returns the new pointer on success; on failure leaves
 * `*cap` unchanged and returns the original `ptr` so callers can assign back
 * without leaking or violating strict aliasing. */
static inline void *vec_grow_size_keep(void *ptr, size_t *cap, size_t elem_size,
                                       size_t need, size_t init_cap,
                                       size_t max_cap) {
    if (need <= *cap) return ptr;
    if (elem_size == 0) return ptr;
    if (max_cap > 0 && need > max_cap) return ptr;

    size_t nc = *cap ? *cap : (init_cap ? init_cap : 8u);
    while (nc < need) {
        if (nc > SIZE_MAX / 2u) {
            nc = need;
            break;
        }
        nc *= 2u;
    }
    if (max_cap > 0 && nc > max_cap) nc = max_cap;
    if (nc > SIZE_MAX / elem_size) return ptr;

    void *np = realloc(ptr, nc * elem_size);
    if (!np) return ptr;
    *cap = nc;
    return np;
}

/* `int`-capacity wrapper around vec_grow_size_keep(). */
static inline void *vec_grow_keep(void *ptr, int *cap, size_t elem_size,
                                  int need, int init_cap, int max_cap) {
    if (need < 0 || *cap < 0) return ptr;
    if (max_cap > 0 && need > max_cap) return ptr;
    if (need <= *cap) return ptr;

    size_t scap = (size_t)*cap;
    size_t sinit = init_cap > 0 ? (size_t)init_cap : 8u;
    size_t smax = max_cap > 0 ? (size_t)max_cap : (size_t)INT_MAX;
    void *np = vec_grow_size_keep(ptr, &scap, elem_size, (size_t)need, sinit, smax);
    if (scap <= (size_t)*cap) return ptr;
    *cap = (int)scap;
    return np;
}

/* Void-pointer helper for generic code that already holds `void **buf`. */
static inline bool vec_grow(void **ptr, int *cap, size_t elem_size,
                            int need, int init_cap) {
    if (!ptr || !cap || need < 0 || *cap < 0) return false;
    if (need <= *cap) return true;
    int prev = *cap;
    *ptr = vec_grow_keep(*ptr, cap, elem_size, need, init_cap, 0);
    return *cap > prev && need <= *cap;
}

/* Type-safe, strict-aliasing-clean growth macros.
 * Arguments `arr`, `cap`, and `need` must be side-effect-free expressions. */
#define VEC_GROW(arr, cap, need, init_cap) \
    (((need) < 0) ? false : \
     (((need) <= (cap)) ? true : \
      ((arr) = vec_grow_keep((arr), &(cap), sizeof(*(arr)), (need), (init_cap), 0), \
       (need) <= (cap))))

#define VEC_GROW_CAPPED(arr, cap, need, init_cap, max_cap) \
    (((need) < 0 || (max_cap) <= 0 || (need) > (max_cap)) ? false : \
     (((need) <= (cap)) ? true : \
      ((arr) = vec_grow_keep((arr), &(cap), sizeof(*(arr)), (need), (init_cap), (max_cap)), \
       (need) <= (cap))))

#define VEC_GROW_SIZE(arr, cap, need, init_cap) \
    (((need) <= (cap)) ? true : \
     ((arr) = vec_grow_size_keep((arr), &(cap), sizeof(*(arr)), (need), (init_cap), 0), \
      (need) <= (cap)))

#define VEC_PUSH(arr, len, cap, init_cap, val) \
    (VEC_GROW((arr), (cap), (len) + 1, (init_cap)) \
         ? ((arr)[(len)++] = (val), true) \
         : false)

#endif /* CORE_VEC_H */

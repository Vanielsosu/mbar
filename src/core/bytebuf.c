/* bytebuf.c — heap-grown byte buffer. */

#include "bytebuf.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Ensure b->data has at least `need` bytes of capacity, doubling from a
 * minimum of 64.  Keeps the buffer NUL-terminated at b->len on success. */
static bool bytebuf_grow(ByteBuf *b, size_t need) {
    if (need <= b->cap) return true;
    size_t ncap = b->cap ? b->cap : 64;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2) {
            ncap = need;
            break;
        }
        ncap *= 2;
    }
    char *p = realloc(b->data, ncap);
    if (!p) return false;
    b->data = p;
    b->cap = ncap;
    b->data[b->len] = '\0';
    return true;
}

void bytebuf_init(ByteBuf *b) {
    if (!b) return;
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void bytebuf_free(ByteBuf *b) {
    if (!b) return;
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

bool bytebuf_append(ByteBuf *b, const char *data, size_t len) {
    if (!b) return false;
    if (len == 0) return true;
    if (!data) return false;
    if (b->len > SIZE_MAX - len || b->len + len > SIZE_MAX - 1) return false;
    size_t need = b->len + len + 1;
    if (!bytebuf_grow(b, need)) return false;
    memmove(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = '\0';
    return true;
}

bool bytebuf_append_str(ByteBuf *b, const char *s) {
    if (!b || !s) return false;
    return bytebuf_append(b, s, strlen(s));
}

bool bytebuf_append_char(ByteBuf *b, char c) {
    return bytebuf_append(b, &c, 1);
}

void bytebuf_clear(ByteBuf *b) {
    if (!b) return;
    b->len = 0;
    if (b->data) b->data[0] = '\0';
}

bool bytebuf_reserve(ByteBuf *b, size_t extra) {
    if (!b) return false;
    if (extra > SIZE_MAX - b->len || b->len + extra > SIZE_MAX - 1)
        return false;
    size_t need = b->len + extra + 1;
    return bytebuf_grow(b, need);
}

const char *bytebuf_cstr(const ByteBuf *b) {
    return (b && b->data) ? b->data : "";
}

size_t bytebuf_len(const ByteBuf *b) {
    return b ? b->len : 0;
}

bool bytebuf_append_capped(ByteBuf *b, const char *data, size_t len,
                           size_t max_total) {
    if (!b) return false;
    if (b->len >= max_total) return true;
    size_t room = max_total - b->len;
    size_t n = len < room ? len : room;
    if (n == 0) return true;
    if (!data) return false;
    return bytebuf_append(b, data, n);
}

/* bytebuf.h — small heap-grown byte buffer with guaranteed NUL termination.
 *
 * The buffer owns a single heap allocation; all growth goes through realloc
 * and doubles the capacity.  After any successful append, reserve, or clear
 * (when data != NULL) the buffer is NUL-terminated at b->data[b->len].
 */
#ifndef MBAR_CORE_BYTEBUF_H
#define MBAR_CORE_BYTEBUF_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ByteBuf { char *data; size_t len; size_t cap; } ByteBuf;

/* Zero the struct.  Safe on NULL. */
void bytebuf_init(ByteBuf *b);

/* Free the allocation and zero the struct.  Safe on NULL, zeroed structs,
 * and repeated calls. */
void bytebuf_free(ByteBuf *b);

/* Append len bytes.  If len == 0 returns true (no allocation); if data is
 * NULL with len > 0 returns false.  On OOM returns false and leaves the old
 * buffer intact.  NUL-terminates on success. */
bool bytebuf_append(ByteBuf *b, const char *data, size_t len);

/* Append a C string.  NULL returns false. */
bool bytebuf_append_str(ByteBuf *b, const char *s);

/* Append one byte. */
bool bytebuf_append_char(ByteBuf *b, char c);

/* Set len to 0, keep the allocation, and NUL-terminate if data != NULL. */
void bytebuf_clear(ByteBuf *b);

/* Ensure cap >= len + extra + 1 (enough for the payload plus terminator). */
bool bytebuf_reserve(ByteBuf *b, size_t extra);

/* Always returns a valid C string ("" when data == NULL). */
const char *bytebuf_cstr(const ByteBuf *b);

size_t bytebuf_len(const ByteBuf *b);

/* Append at most max_total - len bytes, truncating excess.  If len is
 * already >= max_total, appends nothing and returns true.  Returns false on
 * OOM (or when data is NULL and bytes would be appended).  NUL-terminates
 * any successful non-empty append. */
bool bytebuf_append_capped(ByteBuf *b, const char *data, size_t len,
                           size_t max_total);

#ifdef __cplusplus
}
#endif

#endif /* MBAR_CORE_BYTEBUF_H */

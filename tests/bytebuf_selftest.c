/* bytebuf_selftest.c — self-contained checks for src/core/bytebuf.{h,c}. */

#include "core/bytebuf.h"

#include <stdio.h>
#include <string.h>

static int checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL: line %d: %s\n", __LINE__, #cond);                  \
            return 1;                                                        \
        }                                                                    \
        checks++;                                                            \
    } while (0)

int main(void) {
    ByteBuf b;

    /* init / empty cstr */
    memset(&b, 0xA5, sizeof(b));
    bytebuf_init(&b);
    CHECK(b.data == NULL);
    CHECK(b.len == 0);
    CHECK(b.cap == 0);
    CHECK(bytebuf_len(&b) == 0);
    CHECK(strcmp(bytebuf_cstr(&b), "") == 0);

    /* append / append_str / append_char and NUL termination */
    CHECK(bytebuf_append(&b, "abc", 3));
    CHECK(b.len == 3);
    CHECK(strcmp(bytebuf_cstr(&b), "abc") == 0);
    CHECK(b.data[3] == '\0');
    CHECK(bytebuf_append_str(&b, "def"));
    CHECK(b.len == 6);
    CHECK(strcmp(bytebuf_cstr(&b), "abcdef") == 0);
    CHECK(b.data[6] == '\0');
    CHECK(bytebuf_append_char(&b, 'g'));
    CHECK(b.len == 7);
    CHECK(strcmp(bytebuf_cstr(&b), "abcdefg") == 0);
    CHECK(b.data[7] == '\0');
    CHECK(b.cap >= 64);
    CHECK(b.cap >= b.len + 1);

    /* embedded NUL bytes are preserved, buffer still terminated at len */
    bytebuf_clear(&b);
    CHECK(bytebuf_append(&b, "a\0b", 3));
    CHECK(b.len == 3);
    CHECK(b.data[0] == 'a');
    CHECK(b.data[1] == '\0');
    CHECK(b.data[2] == 'b');
    CHECK(b.data[3] == '\0');
    CHECK(strcmp(bytebuf_cstr(&b), "a") == 0);

    /* clear keeps allocation and terminates */
    size_t cap_kept = b.cap;
    bytebuf_clear(&b);
    CHECK(b.len == 0);
    CHECK(b.cap == cap_kept);
    CHECK(b.data != NULL);
    CHECK(b.data[0] == '\0');
    CHECK(strcmp(bytebuf_cstr(&b), "") == 0);

    /* growth beyond 64 bytes, several doublings, 100000 bytes total */
    bytebuf_free(&b);
    bytebuf_init(&b);
    char chunk[100];
    memset(chunk, 'a', sizeof(chunk));
    for (int i = 0; i < 1000; i++) {
        if (!bytebuf_append(&b, chunk, sizeof(chunk))) {
            printf("FAIL: line %d: growth append failed\n", __LINE__);
            return 1;
        }
    }
    CHECK(b.len == 100000);
    CHECK(b.cap >= 100001);
    CHECK(b.data[100000] == '\0');
    CHECK(b.data[99999] == 'a');
    CHECK(b.data[0] == 'a');
    CHECK(b.cap >= 131072); /* at least 64KiB after doubling from 64 */

    /* reserve */
    bytebuf_free(&b);
    CHECK(bytebuf_reserve(&b, 0));
    CHECK(b.data != NULL);
    CHECK(b.cap >= 1);
    CHECK(b.data[0] == '\0');
    CHECK(bytebuf_reserve(&b, 100));
    CHECK(b.cap >= 101);
    CHECK(b.data[0] == '\0');
    size_t cap_reserved = b.cap;
    CHECK(bytebuf_reserve(&b, 10)); /* no shrink */
    CHECK(b.cap == cap_reserved);
    CHECK(bytebuf_append(&b, "hello", 5));
    CHECK(bytebuf_reserve(&b, 995));
    CHECK(b.cap >= 1001);
    CHECK(bytebuf_append_str(&b, "world"));
    CHECK(b.len == 10);
    CHECK(strcmp(bytebuf_cstr(&b), "helloworld") == 0);
    CHECK(b.data[10] == '\0');

    /* append_capped truncation and max_total=0 */
    bytebuf_free(&b);
    bytebuf_init(&b);
    CHECK(bytebuf_append_capped(&b, "abcdef", 6, 4));
    CHECK(b.len == 4);
    CHECK(strcmp(bytebuf_cstr(&b), "abcd") == 0);
    CHECK(b.data[4] == '\0');
    CHECK(bytebuf_append_capped(&b, "xyz", 3, 4)); /* already at limit */
    CHECK(b.len == 4);
    CHECK(strcmp(bytebuf_cstr(&b), "abcd") == 0);
    CHECK(bytebuf_append_capped(&b, "efghij", 6, 10)); /* truncated to 6 */
    CHECK(b.len == 10);
    CHECK(strcmp(bytebuf_cstr(&b), "abcdefghij") == 0);
    CHECK(b.data[10] == '\0');
    bytebuf_clear(&b);
    CHECK(bytebuf_append_capped(&b, "abc", 3, 0)); /* max_total=0 */
    CHECK(b.len == 0);
    CHECK(strcmp(bytebuf_cstr(&b), "") == 0);
    CHECK(bytebuf_append_capped(&b, "abc", 3, 4)); /* room 4 */
    CHECK(bytebuf_append_capped(&b, "defg", 4, 5)); /* room 1 */
    CHECK(b.len == 5);
    CHECK(strcmp(bytebuf_cstr(&b), "abcde") == 0);

    /* NULL argument cases */
    bytebuf_free(&b);
    bytebuf_init(&b);
    CHECK(bytebuf_append(&b, NULL, 1) == false);
    CHECK(bytebuf_append(&b, NULL, 0) == true);
    CHECK(bytebuf_append(&b, "x", 0) == true);
    CHECK(bytebuf_append_str(&b, NULL) == false);
    CHECK(bytebuf_append_str(&b, "") == true);
    CHECK(bytebuf_len(&b) == 0);
    CHECK(bytebuf_append_capped(&b, NULL, 1, 5) == false);
    CHECK(bytebuf_append_capped(&b, NULL, 0, 5) == true);
    CHECK(bytebuf_append_capped(&b, NULL, 1, 0) == true); /* full already */
    CHECK(b.len == 0);
    CHECK(bytebuf_append(&b, "ok", 2));
    CHECK(bytebuf_append(NULL, "x", 1) == false);
    CHECK(bytebuf_append_str(NULL, "x") == false);
    CHECK(bytebuf_append_char(NULL, 'x') == false);
    CHECK(bytebuf_append_capped(NULL, "x", 1, 5) == false);
    CHECK(bytebuf_reserve(NULL, 1) == false);
    CHECK(strcmp(bytebuf_cstr(NULL), "") == 0);
    CHECK(bytebuf_len(NULL) == 0);
    CHECK(strcmp(bytebuf_cstr(&b), "ok") == 0);

    /* free twice safety and zeroing */
    bytebuf_free(&b);
    CHECK(b.data == NULL);
    CHECK(b.len == 0);
    CHECK(b.cap == 0);
    CHECK(strcmp(bytebuf_cstr(&b), "") == 0);
    bytebuf_free(&b);
    CHECK(b.data == NULL);
    CHECK(b.len == 0);
    CHECK(b.cap == 0);

    ByteBuf z;
    memset(&z, 0, sizeof(z));
    bytebuf_free(&z);
    CHECK(z.data == NULL);
    CHECK(z.len == 0);
    CHECK(z.cap == 0);
    bytebuf_free(&z);
    bytebuf_free(NULL);
    bytebuf_init(NULL);
    bytebuf_clear(NULL);

    printf("RESULT: PASS (%d checks)\n", checks);
    return 0;
}

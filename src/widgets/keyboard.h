/* keyboard.h — keyboard layout indicator widget. */
#ifndef MP_KEYBOARD_H
#define MP_KEYBOARD_H

#include <stdbool.h>
#include <stddef.h>

#include "bar.h"
#include "config.h"
#include "widget.h"

#define KEYBOARD_MAX_LAYOUTS 16

typedef struct {
    char code[32];
    char variant[32];
    char label[68];
} KeyboardLayoutEntry;

struct Widget *keyboard_widget_create(struct Bar *bar, const Config *cfg);

/* Push a layout string (from "watch keyboardlayout") to the keyboard widget.
 * Returns false when `w` is not a keyboard widget or the layout is empty. */
bool keyboard_widget_apply_layout(struct Widget *w, const char *layout);

/* Tell the keyboard widget whether the compositor watch stream is active.
 * When active, the widget stops polling "get keyboardlayout"; when it drops
 * out, the interval-based polling fallback resumes on the next tick. */
void keyboard_watch_set_active(bool active);
bool keyboard_watch_is_active(void);

/* ------------------------------------------------------------------ */
/* Pure layout parsing & matching helpers (src/widgets/keyboard_parse.c) */
/* ------------------------------------------------------------------ */

int kb_parse_layout_list(const char *layouts_csv, const char *variants_csv,
                         KeyboardLayoutEntry *out, int max_out);
void kb_expand_home_path(const char *in, char *out, size_t len);
int kb_parse_mango_config(const char *text, KeyboardLayoutEntry *out,
                          int max_out);
int kb_parse_mango_file(const char *path, KeyboardLayoutEntry *out,
                        int max_out);
int kb_match_layout_index(const char *current,
                          const KeyboardLayoutEntry *entries, int count);
void kb_format_switch_cmd(int target_idx, char *out, size_t outlen);
void kb_format_cycle_cmd(const char *current,
                         const KeyboardLayoutEntry *entries, int count,
                         int step, char *out, size_t outlen);

#endif

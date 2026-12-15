/* keyboard.h — keyboard layout indicator widget. */
#ifndef MP_KEYBOARD_H
#define MP_KEYBOARD_H

#include "bar.h"
#include "config.h"
#include "widget.h"

struct Widget *keyboard_widget_create(struct Bar *bar, const Config *cfg);

/* Push a layout string (from "watch keyboardlayout") to the keyboard widget.
 * Returns false when `w` is not a keyboard widget or the layout is empty. */
bool keyboard_widget_apply_layout(struct Widget *w, const char *layout);

/* Tell the keyboard widget whether the compositor watch stream is active.
 * When active, the widget stops polling "get keyboardlayout"; when it drops
 * out, the interval-based polling fallback resumes on the next tick. */
void keyboard_watch_set_active(bool active);
bool keyboard_watch_is_active(void);

#endif

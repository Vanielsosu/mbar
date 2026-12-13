/* keyboard.h — keyboard layout indicator widget. */
#ifndef MP_KEYBOARD_H
#define MP_KEYBOARD_H

#include "bar.h"
#include "config.h"
#include "widget.h"

struct Widget *keyboard_widget_create(struct Bar *bar, const Config *cfg);

#endif

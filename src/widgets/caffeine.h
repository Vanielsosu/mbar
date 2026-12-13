/* caffeine.h — idle/screensaver inhibit toggle widget. */
#ifndef MP_CAFFEINE_H
#define MP_CAFFEINE_H

#include "bar.h"
#include "config.h"
#include "widget.h"

struct Widget *caffeine_widget_create(struct Bar *bar, const Config *cfg);

#endif

/* bar_layout.c — pure bar geometry: measure, position, shrink, hit-test. */

#include "bar_layout.h"

#include <stdlib.h>
#include <string.h>

#include "bar.h" /* bar_center_start inline */

static int layout_measure(Widget *w, int height) {
    int mw = w->ops && w->ops->measure ? w->ops->measure(w, height) : 0;
    if (mw < w->width_min) mw = w->width_min;
    return mw;
}

static int layout_reserve(BarLayout *l, int n) {
    if (n <= l->cap) return 0;
    int nc = l->cap ? l->cap : 8;
    while (nc < n) nc *= 2;
    LayoutBox *nb = realloc(l->boxes, (size_t)nc * sizeof(*nb));
    if (!nb) return -1;
    l->boxes = nb;
    l->cap = nc;
    return 0;
}

int bar_layout_compute(BarLayout *layout, const BarLayoutSpec *spec,
                       Widget *const *left, int nleft,
                       Widget *const *center, int ncenter,
                       Widget *const *right, int nright) {
    if (!layout || !spec) return -1;
    if (nleft < 0) nleft = 0;
    if (ncenter < 0) ncenter = 0;
    if (nright < 0) nright = 0;
    int total_count = nleft + ncenter + nright;

    layout->width = spec->width;
    layout->height = spec->height;
    layout->left_end = spec->padding;
    layout->right_start = spec->width - spec->padding;
    layout->left_width = layout->center_width = layout->right_width = 0;
    layout->count = 0;
    if (total_count <= 0) return 0;
    if (layout_reserve(layout, total_count) < 0) return -1;
    layout->count = total_count;

    int pad = spec->padding;
    int spacing = spec->spacing;
    int h = spec->height;

    /* Left section. */
    int x = pad;
    int left_w = 0;
    for (int i = 0; i < nleft; i++) {
        Widget *w = left[i];
        int mw = layout_measure(w, h);
        w->width = mw;
        w->x = x;
        LayoutBox *b = &layout->boxes[i];
        b->widget = w;
        b->x = x;
        b->y = 0;
        b->width = mw;
        b->height = h;
        left_w += mw + ((i + 1 < nleft) ? spacing : 0);
        x += mw + spacing;
    }
    int left_end = x;

    /* Measure the centre section. */
    int total = 0;
    for (int i = 0; i < ncenter; i++) {
        Widget *w = center[i];
        int mw = layout_measure(w, h);
        w->width = mw;
        total += mw + ((i + 1 < ncenter) ? spacing : 0);
    }

    /* Right section (right-to-left). */
    x = spec->width - pad;
    int right_w = 0;
    for (int i = nright - 1; i >= 0; i--) {
        Widget *w = right[i];
        int mw = layout_measure(w, h);
        w->width = mw;
        x -= mw;
        w->x = x;
        LayoutBox *b = &layout->boxes[nleft + ncenter + i];
        b->widget = w;
        b->x = x;
        b->y = 0;
        b->width = mw;
        b->height = h;
        right_w += mw + ((i > 0) ? spacing : 0);
        x -= spacing;
    }
    int right_start = x;

    /* Shrink an oversized centre section proportionally. */
    int avail = right_start - left_end;
    if (avail < 0) avail = 0;
    if (total > avail && total > 0) {
        int sum = 0;
        for (int i = 0; i < ncenter; i++) sum += center[i]->width;
        int gaps = ncenter > 1 ? spacing * (ncenter - 1) : 0;
        int usable = avail - gaps;
        if (usable < 0) usable = 0;
        int used = 0;
        for (int i = 0; i < ncenter; i++) {
            Widget *w = center[i];
            w->width = sum > 0 ? usable * w->width / sum : 1;
            if (w->width < 1) w->width = 1;
            used += w->width;
        }
        total = used + gaps;
    }

    /* Centre section position. */
    int cx = bar_center_start(spec->width, total, left_end, right_start);
    for (int i = 0; i < ncenter; i++) {
        Widget *w = center[i];
        w->x = cx;
        LayoutBox *b = &layout->boxes[nleft + i];
        b->widget = w;
        b->x = cx;
        b->y = 0;
        b->width = w->width;
        b->height = h;
        cx += w->width + spacing;
    }

    layout->left_end = left_end;
    layout->right_start = right_start;
    layout->left_width = left_w;
    layout->center_width = total;
    layout->right_width = right_w;
    return 0;
}

int bar_effective_exclusive(int thick, int outer_margin, bool exclusive) {
    if (!exclusive) return 0;
    if (thick < 0) thick = 0;
    return thick + (outer_margin > 0 ? outer_margin : 0);
}

LayoutBox *bar_layout_hit(const BarLayout *layout, int x, int y) {
    if (!layout) return NULL;
    for (int i = 0; i < layout->count; i++) {
        LayoutBox *b = &layout->boxes[i];
        if (x >= b->x && x < b->x + b->width && y >= b->y &&
            y < b->y + b->height)
            return b;
    }
    return NULL;
}

void bar_layout_free(BarLayout *layout) {
    if (!layout) return;
    free(layout->boxes);
    memset(layout, 0, sizeof(*layout));
}

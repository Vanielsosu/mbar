/* bar_layout.h — pure horizontal bar layout engine.
 *
 * Measures the widgets of the left, centre and right sections, assigns each
 * widget's x/width (and the matching LayoutBox), shrinks an oversized centre
 * section proportionally, and provides hit-testing.  No Wayland, cairo or
 * config access: unit-tested in tests/test_unit.c. */
#ifndef MP_BAR_LAYOUT_H
#define MP_BAR_LAYOUT_H

#include <stdbool.h>

#include "bar.h" /* Widget typedef + bar_center_start inline */
#include "widget.h"

typedef struct {
    Widget *widget;
    int x, y, width, height;
} LayoutBox;

typedef struct {
    int width, height;
    int left_end;    /* first x free for the centre section (incl. gap) */
    int right_start; /* last x free before the right section (incl. gap) */
    int left_width, center_width, right_width;
    LayoutBox *boxes; /* ordered: left, centre, right */
    int count;
    int cap;
} BarLayout;

typedef struct {
    int width;
    int height;
    int padding;
    int spacing;
} BarLayoutSpec;

/* Compute the layout. Calls each widget's measure hook (when present) with
 * the bar height and writes the resulting x/width back into the widgets.
 * Returns 0 on success, -1 on allocation failure. */
int bar_layout_compute(BarLayout *layout, const BarLayoutSpec *spec,
                       Widget *const *left, int nleft,
                       Widget *const *center, int ncenter,
                       Widget *const *right, int nright);

/* Effective exclusive zone for a bar of thickness `thick` and outer edge
 * margin `outer_margin` (`margin_y` for top/bottom, `margin_x` for left/right). */
int bar_effective_exclusive(int thick, int outer_margin, bool exclusive);

/* Hit-test a bar-local point (x, y); returns the box or NULL in a gap.
 * Boxes are checked in left, centre, right order (left wins an overlap). */
LayoutBox *bar_layout_hit(const BarLayout *layout, int x, int y);

void bar_layout_free(BarLayout *layout);

#endif

/* bar_autohide.c — pure auto-hide state transitions. */

#include "bar_autohide.h"

#include <string.h>

void bar_autohide_init(BarAutohide *ah, bool enabled) {
    if (!ah) return;
    memset(ah, 0, sizeof(*ah));
    ah->enabled = enabled;
}

void bar_autohide_cancel(BarAutohide *ah) {
    if (ah) ah->hide_at = 0;
}

void bar_autohide_on_enter(BarAutohide *ah, long long now) {
    (void)now;
    if (!ah) return;
    ah->hide_at = 0;
    ah->hidden = false;
}

void bar_autohide_on_motion(BarAutohide *ah, long long now) {
    (void)now;
    if (ah) ah->hide_at = 0;
}

void bar_autohide_on_leave(BarAutohide *ah, long long now, int delay_ms,
                           bool pointer_in_dropdown) {
    if (!ah || !ah->enabled || ah->hidden) return;
    if (pointer_in_dropdown) return;
    if (delay_ms < 0) delay_ms = 0;
    ah->hide_at = now + delay_ms;
}

void bar_autohide_arm(BarAutohide *ah, long long now, int delay_ms) {
    if (!ah || !ah->enabled || ah->hidden || ah->hide_at) return;
    if (delay_ms < 0) delay_ms = 0;
    ah->hide_at = now + delay_ms;
}

void bar_autohide_arm_if_idle(BarAutohide *ah, long long now, int delay_ms,
                              bool pointer_inside_bar,
                              bool pointer_in_dropdown, bool dropdown_open) {
    if (!ah || !ah->enabled || ah->hidden || ah->hide_at) return;
    if (pointer_inside_bar || pointer_in_dropdown || dropdown_open) return;
    if (delay_ms < 0) delay_ms = 0;
    ah->hide_at = now + delay_ms;
}

bool bar_autohide_should_hide(const BarAutohide *ah, long long now,
                              bool dropdown_open, bool pointer_in_dropdown) {
    if (!ah || !ah->enabled || ah->hidden || ah->hide_at <= 0) return false;
    if (now < ah->hide_at) return false;
    return !dropdown_open && !pointer_in_dropdown;
}

void bar_autohide_hide(BarAutohide *ah) {
    if (!ah || ah->hidden) return;
    ah->hidden = true;
    ah->hide_at = 0;
}

void bar_autohide_show(BarAutohide *ah) {
    if (!ah) return;
    ah->hidden = false;
    ah->hide_at = 0;
}

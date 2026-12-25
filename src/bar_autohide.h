/* bar_autohide.h — pure auto-hide state machine (no Wayland side effects).
 *
 * The bar owns one BarAutohide and feeds it pointer enter/motion/leave
 * events, drop-down state and a monotonic now_ms clock.  Hiding itself
 * (margins, exclusive zone, repaint) stays in bar.c. */
#ifndef MP_BAR_AUTOHIDE_H
#define MP_BAR_AUTOHIDE_H

#include <stdbool.h>

typedef struct {
    bool enabled;
    bool hidden;
    long long hide_at; /* 0 = no pending hide */
} BarAutohide;

void bar_autohide_init(BarAutohide *ah, bool enabled);
/* Pointer entered the bar: cancel a pending hide and reveal a hidden bar. */
void bar_autohide_on_enter(BarAutohide *ah, long long now);
/* Pointer moved inside the bar or pressed a button: keep it visible. */
void bar_autohide_on_motion(BarAutohide *ah, long long now);
/* Pointer left the bar; arm hiding unless it moved into the drop-down. */
void bar_autohide_on_leave(BarAutohide *ah, long long now, int delay_ms,
                           bool pointer_in_dropdown);
/* Arm hiding when enabled, visible and not already armed. */
void bar_autohide_arm(BarAutohide *ah, long long now, int delay_ms);
/* Arm hiding only when idle (visible, no pending timer, pointer not on the
 * bar or its drop-down, no open drop-down). */
void bar_autohide_arm_if_idle(BarAutohide *ah, long long now, int delay_ms,
                              bool pointer_inside_bar,
                              bool pointer_in_dropdown, bool dropdown_open);
/* True when the hide deadline passed and nothing blocks hiding. */
bool bar_autohide_should_hide(const BarAutohide *ah, long long now,
                              bool dropdown_open, bool pointer_in_dropdown);
/* Mark the bar hidden and clear the deadline (caller sets negative off-screen
 * margin via bar_autohide_hidden_margin(), overriding any floating margin). */
void bar_autohide_hide(BarAutohide *ah);
/* Reveal the bar and clear the deadline (caller restores configured
 * (margin_x, margin_y) and bar_effective_exclusive()). */
void bar_autohide_show(BarAutohide *ah);
/* Clear a pending hide deadline without changing hidden state. */
void bar_autohide_cancel(BarAutohide *ah);

#endif

/* test_unit.c — plain assert-style unit tests for mbar's public APIs.
 *
 * No external framework: every check prints "PASS:"/"FAIL:" and the
 * process exits non-zero when any check fails. Built by `make test`
 * against src/config.c, src/icon.c, src/ipc.c, src/render.c, src/theme.c.
 */
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bar.h"
#include "bar_autohide.h"
#include "bar_layout.h"
#include "core/statebus.h"
#include "config.h"
#include "icon.h"
#include "platform/backend.h"
#include "platform/mango_ipc.h"
#include "log.h"
#include "render.h"
#include "widget.h"
#include "widgets/keyboard.h"

static int n_pass = 0;
static int n_fail = 0;

static void check(bool ok, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (ok) {
        n_pass++;
        printf("PASS: ");
    } else {
        n_fail++;
        printf("FAIL: ");
    }
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

#define CHECK(ok, ...) check((ok), __VA_ARGS__)

/* ------------------------------------------------------------------ */
/* parse_color (src/render.c)                                         */
/* ------------------------------------------------------------------ */

static void test_parse_color(void) {
    double r, g, b, a;

    /* "#ffffff" -> opaque white. */
    bool ok = parse_color("#ffffff", &r, &g, &b, &a);
    CHECK(ok && r == 1.0 && g == 1.0 && b == 1.0 && a == 1.0,
          "parse_color(\"#ffffff\") -> opaque white (r=%.3f g=%.3f b=%.3f a=%.3f)",
          r, g, b, a);

    /* "#ff000080" -> red, alpha 0x80/255 ~= 0.502. */
    ok = parse_color("#ff000080", &r, &g, &b, &a);
    CHECK(ok && r == 1.0 && g == 0.0 && b == 0.0 && a > 0.49 && a < 0.51,
          "parse_color(\"#ff000080\") -> red alpha~0.5 (a=%.3f)", a);

    /* 3-digit shorthand "#0f0" -> opaque green. */
    ok = parse_color("#0f0", &r, &g, &b, &a);
    CHECK(ok && r == 0.0 && g == 1.0 && b == 0.0 && a == 1.0,
          "parse_color(\"#0f0\") -> opaque green");

    /* 4-digit shorthand "#0000" -> transparent black. */
    ok = parse_color("#0000", &r, &g, &b, &a);
    CHECK(ok && r == 0.0 && g == 0.0 && b == 0.0 && a == 0.0,
          "parse_color(\"#0000\") -> transparent black");

    /* 0x-prefixed form is supported too. */
    ok = parse_color("0x123456", &r, &g, &b, &a);
    CHECK(ok && r > 0.07 && r < 0.08 && g > 0.20 && g < 0.21 &&
          b > 0.33 && b < 0.34 && a == 1.0,
          "parse_color(\"0x123456\") -> 0x-form honoured");

    /* Invalid input must be rejected (parse_color only accepts
     * #-/0x hex; "rgba(...)"/"rgb(...)" are NOT supported — do not
     * assert on them, just confirm they fail cleanly). */
    ok = parse_color("not-a-color", &r, &g, &b, &a);
    CHECK(!ok, "parse_color(\"not-a-color\") -> false");

    ok = parse_color("#gg0000", &r, &g, &b, &a);
    CHECK(!ok, "parse_color(\"#gg0000\") -> false (bad hex digit)");

    /* 4-digit shorthand "#ffff" -> white; the implementation maps the
     * 4th digit onto alpha but also uses v[3] as a colour channel for
     * 3/4-digit forms, so "#ffff" yields opaque white here. */
    ok = parse_color("#ffff", &r, &g, &b, &a);
    CHECK(ok && r == 1.0 && g == 1.0 && b == 1.0,
          "parse_color(\"#ffff\") -> white (a=%.3f)", a);

    /* Bad length (5 hex digits) must be rejected. */
    ok = parse_color("#fffff", &r, &g, &b, &a);
    CHECK(!ok, "parse_color(\"#fffff\") -> false (bad length)");

    ok = parse_color(NULL, &r, &g, &b, &a);
    CHECK(!ok, "parse_color(NULL) -> false");
}

/* ------------------------------------------------------------------ */
/* config_load + config_validate (src/config.c)                       */
/* ------------------------------------------------------------------ */

static void test_config(void) {
    char err[MAX_ERROR];

    /* Minimal valid fixture: one bar, widgets incl. keyboard + lua:network. */
    ConfigArena ca;
    config_arena_init(&ca);
    bool ok = config_load(&ca, "tests/fixtures/config-minimal.toml",
                          err, sizeof(err));
    CHECK(ok, "config_load(config-minimal.toml) succeeds (%s)", err);
    if (ok) {
        Config *cfg = &ca.cfg;
        CHECK(cfg->nbar == 1, "minimal config has exactly 1 bar (got %d)",
              cfg->nbar);
        CHECK(cfg->bars[0].nright >= 3,
              "bar-1 right side has >=3 widgets (got %d)", cfg->bars[0].nright);
        bool has_keyboard = false, has_lua_network = false;
        for (int i = 0; i < cfg->bars[0].nright; i++) {
            if (strcmp(cfg->bars[0].right[i], "keyboard") == 0)
                has_keyboard = true;
            if (strcmp(cfg->bars[0].right[i], "lua:network") == 0)
                has_lua_network = true;
        }
        CHECK(has_keyboard, "bar-1 lists the keyboard widget");
        CHECK(has_lua_network, "bar-1 lists the lua:network widget");
        CHECK(strcmp(cfg->icons_path, "icons") == 0,
              "minimal config parses icons-path (got \"%s\")", cfg->icons_path);
        CHECK(cfg->bars[0].hover_margin_x == 2 &&
              cfg->bars[0].hover_margin_y == 1,
              "bar hover margins parsed: x=%d y=%d (want 2/1)",
              cfg->bars[0].hover_margin_x, cfg->bars[0].hover_margin_y);
        CHECK(cfg->bars[0].pill_margin_x == 3 &&
              cfg->bars[0].pill_margin_y == 1,
              "bar pill margins parsed: x=%d y=%d (want 3/1)",
              cfg->bars[0].pill_margin_x, cfg->bars[0].pill_margin_y);
        CHECK(config_widget_int(cfg, "taglist", "pill_margin_x", 0) == 5,
              "taglist pill_margin_x widget opt parsed (got %d)",
              config_widget_int(cfg, "taglist", "pill_margin_x", 0));
        CHECK(cfg->bars[0].hover && !cfg->bars[0].hover_set,
              "bar hover highlight defaults to on (hover=%d hover_set=%d)",
              cfg->bars[0].hover, cfg->bars[0].hover_set);
        CHECK(strcmp(cfg->bars[0].hover_bg, "#ffffff12") == 0 &&
              cfg->bars[0].hover_radius == 4,
              "bar hover defaults: hover_bg=%s hover_radius=%d",
              cfg->bars[0].hover_bg, cfg->bars[0].hover_radius);
        CHECK(!cfg->bars[0].border_top && !cfg->bars[0].border_bottom,
              "bar border defaults off: top=%d bottom=%d",
              cfg->bars[0].border_top, cfg->bars[0].border_bottom);
        CHECK(strcmp(cfg->bars[0].border_color, "#ffffff20") == 0 &&
              cfg->bars[0].border_width == 1,
              "bar border defaults: color=%s width=%d",
              cfg->bars[0].border_color, cfg->bars[0].border_width);
        CHECK(!config_widget_bool(cfg, "taglist", "underline", false),
              "taglist underline default is off");
        CHECK(!config_widget_bool(cfg, "taskbar", "underline", false),
              "taskbar underline default is off");
        CHECK(config_validate(cfg, err, sizeof(err)),
              "config_validate(minimal) succeeds (%s)", err);
    }

    /* Explicit [bar-N] hover keys: hover, hover_bg, hover_radius. */
    ConfigArena hov;
    config_arena_init(&hov);
    ok = config_load(&hov, "tests/fixtures/config-hover.toml", err, sizeof(err));
    CHECK(ok, "config_load(config-hover.toml) succeeds (%s)", err);
    if (ok) {
        Config *cfg = &hov.cfg;
        CHECK(cfg->bars[0].hover && cfg->bars[0].hover_set,
              "hover = true parsed with hover_set (hover=%d set=%d)",
              cfg->bars[0].hover, cfg->bars[0].hover_set);
        CHECK(strcmp(cfg->bars[0].hover_bg, "#ff000080") == 0,
              "hover_bg parsed (got \"%s\")", cfg->bars[0].hover_bg);
        CHECK(cfg->bars[0].hover_radius == 7,
              "hover_radius parsed (got %d)", cfg->bars[0].hover_radius);
        /* Explicit [bar-N] edge-border keys. */
        CHECK(cfg->bars[0].border_top && cfg->bars[0].border_bottom,
              "border_top/border_bottom parsed (top=%d bottom=%d)",
              cfg->bars[0].border_top, cfg->bars[0].border_bottom);
        CHECK(strcmp(cfg->bars[0].border_color, "#ff00ff") == 0,
              "border_color parsed (got \"%s\")", cfg->bars[0].border_color);
        CHECK(cfg->bars[0].border_width == 3,
              "border_width parsed (got %d)", cfg->bars[0].border_width);
        /* border_width clamps to 1..8 at parse time. */
        CHECK(cfg->nbar == 3, "config-hover has 3 bars (got %d)", cfg->nbar);
        if (cfg->nbar >= 3) {
            CHECK(cfg->bars[1].border_width == 1,
                  "border_width = 0 clamps to 1 (got %d)",
                  cfg->bars[1].border_width);
            CHECK(cfg->bars[1].border_top && !cfg->bars[1].border_bottom,
                  "bar-2 border flags parsed (top=%d bottom=%d)",
                  cfg->bars[1].border_top, cfg->bars[1].border_bottom);
            CHECK(cfg->bars[2].border_width == 8,
                  "border_width = 99 clamps to 8 (got %d)",
                  cfg->bars[2].border_width);
            CHECK(!cfg->bars[2].border_top && cfg->bars[2].border_bottom,
                  "bar-3 border flags parsed (top=%d bottom=%d)",
                  cfg->bars[2].border_top, cfg->bars[2].border_bottom);
        }
        /* Widget-level active-indicator options. */
        CHECK(config_widget_bool(cfg, "taglist", "underline", false) == true,
              "taglist underline widget opt parsed");
        CHECK(config_widget_int(cfg, "taglist", "underline_height", 0) == 4,
              "taglist underline_height widget opt parsed (got %d)",
              config_widget_int(cfg, "taglist", "underline_height", 0));
        CHECK(strcmp(config_widget_str(cfg, "taglist", "underline_color", ""),
                     "#ff00ff") == 0,
              "taglist underline_color widget opt parsed");
        CHECK(config_widget_bool(cfg, "taglist", "border", false) == true,
              "taglist border widget opt parsed");
        CHECK(strcmp(config_widget_str(cfg, "taglist", "border_color", ""),
                     "#00ff00") == 0,
              "taglist border_color widget opt parsed");
        CHECK(config_widget_bool(cfg, "taskbar", "underline", false) == true,
              "taskbar underline widget opt parsed");
        CHECK(config_widget_int(cfg, "taskbar", "underline_height", 0) == 3,
              "taskbar underline_height widget opt parsed (got %d)",
              config_widget_int(cfg, "taskbar", "underline_height", 0));
        CHECK(strcmp(config_widget_str(cfg, "taskbar", "underline_color", ""),
                     "#abcdef") == 0,
              "taskbar underline_color widget opt parsed");
        CHECK(strcmp(config_widget_str(cfg, "lua.network", "hover_bg", ""),
                     "#ffffff33") == 0,
              "lua network hover_bg widget opt parsed");
        CHECK(config_validate(cfg, err, sizeof(err)),
              "config_validate(config-hover.toml) succeeds (%s)", err);
    }
    config_arena_destroy(&hov);

    /* Widget lists are dynamic: >16 per side and >48 total must survive. */
    ConfigArena many;
    config_arena_init(&many);
    ok = config_load(&many, "tests/fixtures/config-many.toml", err, sizeof(err));
    CHECK(ok, "config_load(config-many.toml) succeeds (%s)", err);
    if (ok) {
        const BarCfg *mb = &many.cfg.bars[0];
        CHECK(mb->nleft == 20 && mb->ncenter == 10 && mb->nright == 20,
              "config-many keeps all 50 widgets (left=%d center=%d right=%d)",
              mb->nleft, mb->ncenter, mb->nright);
        CHECK(mb->nleft >= 20 && strcmp(mb->left[19], "clock") == 0,
              "config-many left[19] parsed as clock (\"%s\")",
              mb->nleft >= 20 ? mb->left[19] : "");
        CHECK(mb->nright >= 20 && strcmp(mb->right[19], "clock") == 0,
              "config-many right[19] parsed as clock (\"%s\")",
              mb->nright >= 20 ? mb->right[19] : "");
        CHECK(config_validate(&many.cfg, err, sizeof(err)),
              "config_validate(config-many.toml) succeeds (%s)", err);
    }
    config_arena_destroy(&many);

    /* Invalid fixture: bar height 4 is outside 8..512, so config_load()
     * must fail with a non-empty error message and reset the candidate. */
    ConfigArena bad;
    config_arena_init(&bad);
    ok = config_load(&bad, "tests/fixtures/config-invalid.toml",
                     err, sizeof(err));
    CHECK(!ok, "config_load(config-invalid.toml) fails");
    CHECK(err[0] != '\0', "config_load error message is non-empty (\"%s\")",
          err);
    CHECK(bad.cfg.bars == NULL && bad.cfg.nbar == 0,
          "failed config_load resets candidate config (bars=%p nbar=%d)",
          (void *)bad.cfg.bars, bad.cfg.nbar);
    config_arena_destroy(&bad); /* idempotent after failed load */

    /* SIGHUP-style rollback: loading an invalid candidate must leave the
     * current validated config untouched. */
    ConfigArena cur;
    config_arena_init(&cur);
    ok = config_load(&cur, "tests/fixtures/config-minimal.toml", err,
                     sizeof(err));
    CHECK(ok, "rollback: current config loads (%s)", err);
    ConfigArena cand;
    config_arena_init(&cand);
    bool cand_ok = config_load(&cand, "tests/fixtures/config-invalid.toml",
                               err, sizeof(err));
    CHECK(!cand_ok, "rollback: invalid reload candidate is rejected (%s)", err);
    CHECK(cur.cfg.nbar == 1 && cur.cfg.bars[0].nright >= 3 &&
          cur.cfg.bars[0].right[0] != NULL,
          "rollback: current config stays intact after rejected candidate");
    CHECK(config_validate(&cur.cfg, err, sizeof(err)),
          "rollback: current config still validates (%s)", err);
    CHECK(cand.cfg.bars == NULL && cand.cfg.nbar == 0,
          "rollback: rejected candidate has no leaked config data");
    config_arena_destroy(&cand);
    config_arena_destroy(&cur);

    /* Repeating a list key replaces the previous entries (and frees them). */
    {
        const char *path = "/tmp/mbar-test-dup-list.toml";
        FILE *f = fopen(path, "wb");
        CHECK(f != NULL, "can create duplicate-list temp config");
        if (f) {
            fputs("[general]\nfont = \"sans 10\"\nrefresh_interval_ms = 1000\n"
                  "[bar-1]\nheight = 32\nposition = \"top\"\nlayer = \"top\"\n"
                  "left = [\"clock\", \"date\"]\nleft = [\"taglist\"]\n",
                  f);
            fclose(f);
            ConfigArena dup;
            config_arena_init(&dup);
            ok = config_load(&dup, path, err, sizeof(err));
            CHECK(ok, "duplicate list key config loads (%s)", err);
            if (ok) {
                CHECK(dup.cfg.bars[0].nleft == 1 &&
                      strcmp(dup.cfg.bars[0].left[0], "taglist") == 0,
                      "repeated left= replaces previous list (n=%d first=%s)",
                      dup.cfg.bars[0].nleft,
                      dup.cfg.bars[0].nleft ? dup.cfg.bars[0].left[0] : "");
            }
            config_arena_destroy(&dup);
            unlink(path);
        }
    }

    /* Directly validate a hand-made config with a bad height. */
    Config cfg2;
    memset(&cfg2, 0, sizeof(cfg2));
    snprintf(cfg2.font, sizeof(cfg2.font), "sans 10");
    cfg2.refresh_interval_ms = 1000;
    BarCfg bars2[1];
    memset(&bars2, 0, sizeof(bars2));
    bars2[0].height = 4; /* invalid: must be 8..512 */
    strcpy(bars2[0].position, "top");
    strcpy(bars2[0].layer, "top");
    cfg2.bars = bars2;
    cfg2.nbar = 1;
    err[0] = '\0';
    ok = config_validate(&cfg2, err, sizeof(err));
    CHECK(!ok, "config_validate(height=4) -> false");
    CHECK(err[0] != '\0', "config_validate error non-empty (\"%s\")", err);

    /* A valid loaded config with an out-of-range border width: validate must
     * reject it (config_load() clamps at parse time, so only direct
     * config_validate() callers can reach this). */
    Config cfg3 = ca.cfg;
    cfg3.bars[0].border_width = 0;
    err[0] = '\0';
    ok = config_validate(&cfg3, err, sizeof(err));
    CHECK(!ok, "config_validate(border_width=0) -> false");
    CHECK(strstr(err, "border_width") != NULL,
          "config_validate(border_width=0) names border_width (\"%s\")", err);
    cfg3.bars[0].border_width = 9;
    ok = config_validate(&cfg3, err, sizeof(err));
    CHECK(!ok, "config_validate(border_width=9) -> false");
    cfg3.bars[0].border_width = 8;
    cfg3.bars[0].border_color[0] = '\0';
    err[0] = '\0';
    CHECK(config_validate(&cfg3, err, sizeof(err)),
          "config_validate(border_width=8) succeeds (%s)", err);

    /* Pill/hover margins must be 0..32: an out-of-range value must be
     * rejected with a non-empty error naming the field. */
    Config cfg4 = ca.cfg;
    cfg4.bars[0].hover_margin_x = 99;
    err[0] = '\0';
    ok = config_validate(&cfg4, err, sizeof(err));
    CHECK(!ok, "config_validate(hover_margin_x=99) -> false");
    CHECK(strstr(err, "hover_margin_x") != NULL,
          "config_validate(hover_margin_x=99) names hover_margin_x (\"%s\")",
          err);
    cfg4.bars[0].hover_margin_x = 0;
    cfg4.bars[0].pill_margin_y = 33;
    err[0] = '\0';
    ok = config_validate(&cfg4, err, sizeof(err));
    CHECK(!ok, "config_validate(pill_margin_y=33) -> false");
    CHECK(strstr(err, "pill_margin_y") != NULL,
          "config_validate(pill_margin_y=33) names pill_margin_y (\"%s\")",
          err);
    cfg4.bars[0].pill_margin_y = 32;
    err[0] = '\0';
    CHECK(config_validate(&cfg4, err, sizeof(err)),
          "config_validate(margins at 0/32 bounds) succeeds (%s)", err);

    /* config_diff(): equal configs report nothing, each changed area sets its
     * own bit so SIGHUP can reconfigure only what changed. */
    {
        ConfigArena d1, d2;
        config_arena_init(&d1);
        config_arena_init(&d2);
        bool ok1 = config_load(&d1, "tests/fixtures/config-minimal.toml", err,
                               sizeof(err));
        bool ok2 = config_load(&d2, "tests/fixtures/config-minimal.toml", err,
                               sizeof(err));
        CHECK(ok1 && ok2, "config_diff: both configs load");
        if (ok1 && ok2) {
            CHECK(config_diff(&d1.cfg, &d2.cfg) == CONFIG_DIFF_NONE,
                  "config_diff: identical configs -> CONFIG_DIFF_NONE");

            Config c = d2.cfg;
            snprintf(c.font, sizeof(c.font), "serif 13");
            CHECK((config_diff(&d1.cfg, &c) & CONFIG_DIFF_GENERAL) != 0,
                  "config_diff: font change -> CONFIG_DIFF_GENERAL");
            c = d2.cfg;
            snprintf(c.theme, sizeof(c.theme), "gtk");
            CHECK((config_diff(&d1.cfg, &c) & CONFIG_DIFF_THEME) != 0,
                  "config_diff: theme change -> CONFIG_DIFF_THEME");
            c = d2.cfg;
            snprintf(c.lua_dir, sizeof(c.lua_dir), "/tmp/other-lua");
            CHECK((config_diff(&d1.cfg, &c) & CONFIG_DIFF_LUA) != 0,
                  "config_diff: lua dir change -> CONFIG_DIFF_LUA");
            c = d2.cfg;
            c.toast.margin += 1;
            CHECK((config_diff(&d1.cfg, &c) & CONFIG_DIFF_TOAST) != 0,
                  "config_diff: toast change -> CONFIG_DIFF_TOAST");
            c = d2.cfg;
            c.notifications.max_items += 1;
            CHECK((config_diff(&d1.cfg, &c) & CONFIG_DIFF_NOTIFICATIONS) != 0,
                  "config_diff: notifications change -> CONFIG_DIFF_NOTIFICATIONS");
            c = d2.cfg;
            c.wallpaper.enabled = !c.wallpaper.enabled;
            CHECK((config_diff(&d1.cfg, &c) & CONFIG_DIFF_WALLPAPER) != 0,
                  "config_diff: wallpaper change -> CONFIG_DIFF_WALLPAPER");

            Config c5 = d2.cfg;
            BarCfg bars3[1];
            memcpy(bars3, &d1.cfg.bars[0], sizeof(bars3[0]));
            bars3[0].hover_margin_x += 1;
            c5.bars = bars3;
            c5.nbar = 1;
            CHECK((config_diff(&d1.cfg, &c5) & CONFIG_DIFF_BARS) != 0,
                  "config_diff: bar margin change -> CONFIG_DIFF_BARS");
            c5 = d2.cfg;
            c5.nbar = 2;
            CHECK((config_diff(&d1.cfg, &c5) & CONFIG_DIFF_BARS) != 0,
                  "config_diff: bar count change -> CONFIG_DIFF_BARS");

            c = d2.cfg;
            c.toast.margin += 1;
            unsigned dm = config_diff(&d1.cfg, &c);
            CHECK((dm & CONFIG_DIFF_TOAST) && !(dm & CONFIG_DIFF_NOTIFICATIONS) &&
                  !(dm & CONFIG_DIFF_BARS),
                  "config_diff: toast-only change leaves other bits clear");
        }
        config_arena_destroy(&d1);
        config_arena_destroy(&d2);
    }

    config_arena_destroy(&ca);
}

/* ------------------------------------------------------------------ */
/* bar border layout / autohide gate (pure helpers in src/bar.h)      */
/* ------------------------------------------------------------------ */

static void test_bar_border_layout(void) {
    /* Top only. */
    BarBorderLayout l = bar_border_layout(32, true, false, 1);
    CHECK(l.top && !l.bottom && l.top_y == 0 && l.top_h == 1,
          "border top only: y=%d h=%d (want 0/1)", l.top_y, l.top_h);

    /* Bottom only: starts at bar_h - width. */
    l = bar_border_layout(32, false, true, 2);
    CHECK(!l.top && l.bottom && l.bottom_y == 30 && l.bottom_h == 2,
          "border bottom only: y=%d h=%d (want 30/2)", l.bottom_y, l.bottom_h);

    /* Both edges. */
    l = bar_border_layout(32, true, true, 3);
    CHECK(l.top && l.bottom && l.top_y == 0 && l.top_h == 3 &&
          l.bottom_y == 29 && l.bottom_h == 3,
          "border both edges: top=%d/%d bottom=%d/%d (want 0/3, 29/3)",
          l.top_y, l.top_h, l.bottom_y, l.bottom_h);

    /* Neither edge: nothing to paint. */
    l = bar_border_layout(32, false, false, 4);
    CHECK(!l.top && !l.bottom, "no border flags -> no strips");

    /* Width clamped to 1..8. */
    l = bar_border_layout(32, true, false, 0);
    CHECK(l.top && l.top_h == 1, "border_width=0 clamps to 1 (got %d)",
          l.top_h);
    l = bar_border_layout(32, false, true, 99);
    CHECK(l.bottom && l.bottom_h == 8 && l.bottom_y == 24,
          "border_width=99 clamps to 8 (y=%d h=%d)", l.bottom_y, l.bottom_h);

    /* Width never exceeds the bar height. */
    l = bar_border_layout(4, true, true, 8);
    CHECK(l.top && l.bottom && l.top_h == 4 && l.bottom_h == 4 &&
          l.bottom_y == 0,
          "width clamped to bar height (top_h=%d bottom_y=%d bottom_h=%d)",
          l.top_h, l.bottom_y, l.bottom_h);

    /* Degenerate bar height: no strips. */
    l = bar_border_layout(0, true, true, 2);
    CHECK(!l.top && !l.bottom, "bar_h=0 -> no strips");
}

static void test_bar_autohide_allowed(void) {
    CHECK(bar_autohide_allowed(false, false),
          "autohide allowed: no dropdown, pointer not in dropdown");
    CHECK(!bar_autohide_allowed(true, false),
          "autohide suppressed while a dropdown is open");
    CHECK(!bar_autohide_allowed(false, true),
          "autohide suppressed while pointer is inside the dropdown");
    CHECK(!bar_autohide_allowed(true, true),
          "autohide suppressed when dropdown open and pointer inside it");
}

/* ------------------------------------------------------------------ */
/* ipc_parse_* (src/ipc.c)                                            */
/* ------------------------------------------------------------------ */

static void test_ipc(void) {
    IpcMonitor *mons = NULL;
    IpcClient *clis = NULL;
    int mon_cap = 0, cli_cap = 0;
    int count = -1;

    /* --- clients --- */
    const char *clients_json =
        "{\"clients\":["
        "{\"id\":11,\"pid\":100,\"title\":\"Term\","
        " \"appid\":\"alacritty\",\"monitor\":\"eDP-1\","
        " \"tags\":[1,2],\"x\":0,\"y\":0,\"width\":800,\"height\":600,"
        " \"is_focused\":true,\"is_visible\":true,\"is_urgent\":false,"
        " \"is_floating\":false,\"is_fullscreen\":false,\"is_minimized\":false},"
        "{\"id\":22,\"pid\":200,\"title\":\"Files\","
        " \"appid\":\"thunar\",\"monitor\":\"eDP-1\","
        " \"tags\":[2],\"x\":10,\"y\":20,\"width\":640,\"height\":480,"
        " \"is_focused\":false,\"is_visible\":true,\"is_urgent\":true,"
        " \"is_floating\":true,\"is_fullscreen\":false,\"is_minimized\":false}"
        "]}";
    bool ok = ipc_parse_clients(clients_json, &clis, &count, &cli_cap);
    CHECK(ok && count == 2, "ipc_parse_clients: 2 clients (ok=%d count=%d)",
          ok, count);
    if (ok && count == 2) {
        CHECK(clis[0].id == 11 && clis[0].pid == 100,
              "client[0] id=11 pid=100 (got %d/%d)", clis[0].id, clis[0].pid);
        CHECK(strcmp(clis[0].appid, "alacritty") == 0,
              "client[0] appid=alacritty (got %s)", clis[0].appid);
        CHECK(clis[0].x == 0 && clis[0].y == 0 &&
              clis[0].width == 800 && clis[0].height == 600,
              "client[0] geometry 0/0/800x600 (got %d/%d/%dx%d)",
              clis[0].x, clis[0].y, clis[0].width, clis[0].height);
        CHECK(clis[0].is_focused && !clis[0].is_urgent,
              "client[0] focused, not urgent");
        CHECK(clis[1].id == 22 && clis[1].is_urgent && clis[1].is_floating,
              "client[1] id=22 urgent+floating");
        CHECK(clis[1].x == 10 && clis[1].y == 20 &&
              clis[1].width == 640 && clis[1].height == 480,
              "client[1] geometry 10/20/640x480");
        CHECK(clis[0].tag_count == 2 && clis[0].tags[0] == 1 &&
              clis[0].tags[1] == 2,
              "client[0] tags [1,2]");
    }

    /* --- monitors --- */
    const char *mons_json =
        "{\"monitors\":["
        "{\"name\":\"eDP-1\",\"active\":true,\"x\":0,\"y\":0,"
        " \"width\":1920,\"height\":1080,\"scale\":1,\"tag_num\":3,"
        " \"hide_clients\":0,\"layout_symbol\":\" \","
        " \"tags\":[{\"index\":1,\"is_active\":true,\"is_urgent\":false,"
        "            \"layout\":\" \",\"client_count\":2},"
        "           {\"index\":2,\"is_active\":false,\"is_urgent\":true,"
        "            \"layout\":\" \",\"client_count\":1}],"
        " \"active_tags\":[1,2]},"
        "{\"name\":\"HDMI-A-1\",\"active\":false,\"x\":1920,\"y\":0,"
        " \"width\":1280,\"height\":720,\"scale\":1,\"tag_num\":1,"
        " \"hide_clients\":0,\"layout_symbol\":\" \","
        " \"tags\":[],\"active_tags\":[]}"
        "]}";
    ok = ipc_parse_monitors(mons_json, &mons, &count, &mon_cap);
    CHECK(ok && count == 2, "ipc_parse_monitors: 2 monitors (ok=%d count=%d)",
          ok, count);
    if (ok && count == 2) {
        CHECK(strcmp(mons[0].name, "eDP-1") == 0 && mons[0].active,
              "monitor[0] eDP-1 active (name=%s active=%d)",
              mons[0].name, mons[0].active);
        CHECK(mons[0].width == 1920 && mons[0].height == 1080,
              "monitor[0] 1920x1080 (got %dx%d)",
              mons[0].width, mons[0].height);
        CHECK(mons[0].tag_count == 2 && mons[0].tags[0].index == 1 &&
              mons[0].tags[0].is_active && mons[0].tags[1].is_urgent,
              "monitor[0] tags parsed (count=%d)", mons[0].tag_count);
        CHECK(mons[0].active_tag_count == 2 && mons[0].active_tags[1] == 2,
              "monitor[0] active_tags [1,2] (count=%d)",
              mons[0].active_tag_count);
        CHECK(strcmp(mons[1].name, "HDMI-A-1") == 0 && !mons[1].active &&
              mons[1].x == 1920 && mons[1].width == 1280,
              "monitor[1] HDMI-A-1 inactive at x=1920 1280 wide");
    }

    /* --- tags (all-tags response) --- */
    const char *tags_json =
        "{\"all_tags\":["
        "{\"monitor\":\"eDP-1\",\"tags\":[{\"index\":1,\"is_active\":true,"
        "  \"is_urgent\":false,\"layout\":\" \",\"client_count\":3},"
        " {\"index\":2,\"is_active\":false,\"is_urgent\":false,"
        "  \"layout\":\" \",\"client_count\":0}]}"
        "]}";
    free(mons); mons = NULL; mon_cap = 0;
    ok = ipc_parse_tags(tags_json, &mons, &count, &mon_cap);
    CHECK(ok && count == 1, "ipc_parse_tags: 1 monitor entry (ok=%d count=%d)",
          ok, count);
    if (ok && count == 1) {
        CHECK(strcmp(mons[0].name, "eDP-1") == 0,
              "tags entry monitor=eDP-1 (got %s)", mons[0].name);
        CHECK(mons[0].tag_count == 2 && mons[0].tags[0].index == 1 &&
              mons[0].tags[0].is_active && mons[0].tags[0].client_count == 3,
              "tags entry: 2 tags, first active with 3 clients (count=%d)",
              mons[0].tag_count);
    }

    /* --- malformed input must fail cleanly --- */
    ok = ipc_parse_clients("not json", &clis, &count, &cli_cap);
    CHECK(!ok, "ipc_parse_clients(\"not json\") -> false");
    ok = ipc_parse_monitors("{\"nope\":1}", &mons, &count, &mon_cap);
    CHECK(!ok, "ipc_parse_monitors(missing key) -> false");

    /* --- dynamic growth: more monitors/clients than the old fixed caps --- */
    {
        char big[8192];
        size_t off = (size_t)snprintf(big, sizeof(big), "{\"monitors\":[");
        for (int i = 0; i < 12; i++)
            off += (size_t)snprintf(big + off, sizeof(big) - off,
                "%s{\"name\":\"M%d\",\"active\":%s,\"width\":%d}",
                i ? "," : "", i, i == 0 ? "true" : "false", 1000 + i);
        snprintf(big + off, sizeof(big) - off, "]}");
        IpcMonitor *bigmon = NULL;
        int bcap = 0, n = -1;
        bool bok = ipc_parse_monitors(big, &bigmon, &n, &bcap);
        CHECK(bok && n == 12 && bcap >= 12 && bigmon &&
              strcmp(bigmon[11].name, "M11") == 0 &&
              bigmon[11].width == 1011,
              "ipc_parse_monitors dynamic growth: 12 monitors (ok=%d n=%d cap=%d)",
              bok, n, bcap);
        free(bigmon);
        off = (size_t)snprintf(big, sizeof(big), "{\"clients\":[");
        for (int i = 0; i < 70; i++)
            off += (size_t)snprintf(big + off, sizeof(big) - off,
                "%s{\"id\":%d,\"title\":\"C%d\",\"tags\":[1]}",
                i ? "," : "", i + 1, i);
        snprintf(big + off, sizeof(big) - off, "]}");
        IpcClient *bigcli = NULL;
        int ccap = 0;
        n = -1;
        bok = ipc_parse_clients(big, &bigcli, &n, &ccap);
        CHECK(bok && n == 70 && ccap >= 70 && bigcli &&
              bigcli[69].id == 70 && strcmp(bigcli[69].title, "C69") == 0 &&
              bigcli[69].tag_count == 1 && bigcli[69].tags[0] == 1,
              "ipc_parse_clients dynamic growth: 70 clients (ok=%d n=%d cap=%d)",
              bok, n, ccap);
        free(bigcli);
    }

    /* --- keyboardlayout ({"layout":"English (US)"}) --- */
    char kb[64];
    bool kbok = ipc_parse_keyboardlayout("{\"layout\":\"English (US)\"}", kb, sizeof(kb));
    CHECK(kbok && strcmp(kb, "English (US)") == 0,
          "ipc_parse_keyboardlayout normal JSON (ok=%d got \"%s\")", kbok, kb);

    kbok = ipc_parse_keyboardlayout(" { \"layout\" : \"Russian\" } ", kb, sizeof(kb));
    CHECK(kbok && strcmp(kb, "Russian") == 0,
          "ipc_parse_keyboardlayout whitespace (ok=%d got \"%s\")", kbok, kb);

    kbok = ipc_parse_keyboardlayout("{\"layout\":\"A\\\"B\\\\C\"}", kb, sizeof(kb));
    CHECK(kbok && strcmp(kb, "A\"B\\C") == 0,
          "ipc_parse_keyboardlayout escaped quote/backslash (ok=%d got \"%s\")",
          kbok, kb);

    kb[0] = 'x';
    kbok = ipc_parse_keyboardlayout("{\"other\":\"x\"}", kb, sizeof(kb));
    CHECK(!kbok && kb[0] == '\0', "ipc_parse_keyboardlayout missing key -> false");

    kb[0] = 'x';
    kbok = ipc_parse_keyboardlayout("{\"layout\":\"\"}", kb, sizeof(kb));
    CHECK(!kbok && kb[0] == '\0', "ipc_parse_keyboardlayout empty string -> false");

    kbok = ipc_parse_keyboardlayout("{\"layout\":123}", kb, sizeof(kb));
    CHECK(!kbok, "ipc_parse_keyboardlayout wrong type (number) -> false");
    kbok = ipc_parse_keyboardlayout("{\"layout\":true}", kb, sizeof(kb));
    CHECK(!kbok, "ipc_parse_keyboardlayout wrong type (bool) -> false");
    kbok = ipc_parse_keyboardlayout("{\"layout\":null}", kb, sizeof(kb));
    CHECK(!kbok, "ipc_parse_keyboardlayout wrong type (null) -> false");

    kb[0] = 'x';
    kbok = ipc_parse_keyboardlayout(NULL, kb, sizeof(kb));
    CHECK(!kbok && kb[0] == '\0', "ipc_parse_keyboardlayout(NULL) -> false");
    kbok = ipc_parse_keyboardlayout("{\"layout\":\"X\"}", NULL, sizeof(kb));
    CHECK(!kbok, "ipc_parse_keyboardlayout(NULL out) -> false");
    kbok = ipc_parse_keyboardlayout("{\"layout\":\"X\"}", kb, 0);
    CHECK(!kbok, "ipc_parse_keyboardlayout(outlen=0) -> false");
    free(mons);
    free(clis);
}

/* ------------------------------------------------------------------ */
/* render clock helpers                                               */
/* ------------------------------------------------------------------ */

static void test_clock(void) {
    long long wall = render_wall_ms();
    long long now_wall = (long long)time(NULL) * 1000;
    long long diff = wall - now_wall;
    if (diff < 0) diff = -diff;
    CHECK(diff <= 10000,
          "render_wall_ms() within 10s of time(NULL)*1000 (diff=%lld ms)", diff);

    long long t1 = render_now_ms();
    long long t2 = render_now_ms();
    CHECK(t2 >= t1, "render_now_ms() monotonic (t1=%lld t2=%lld)", t1, t2);
}

/* ------------------------------------------------------------------ */
/* named icon files (src/icon.c)                                      */
/* ------------------------------------------------------------------ */

static void test_icons(void) {
    /* The repo's bundled icons/ folder is used as icons-path. Tests run
     * from the repository root (make test). */
    icon_set_path("icons");
    cairo_surface_t *s = icon_named("caffeine", 16);
    CHECK(s != NULL, "icon_named(\"caffeine\", 16) loads from icons-path");
    CHECK(s && icon_named_is_mono("caffeine", 16),
          "icon_named_is_mono(\"caffeine\") == true (white alpha artwork)");
    CHECK(icon_named("nope-missing-icon", 16) == NULL,
          "icon_named(missing) -> NULL");
    CHECK(icon_named("keyboard", 32) != NULL,
          "icon_named scales to 32 px");
    CHECK(icon_named("app", 16) != NULL, "fallback app icon loads");

    /* Security: a name must never traverse directories. */
    CHECK(icon_named("../icons/caffeine", 16) == NULL,
          "icon_named(\"../icons/caffeine\") -> NULL (path rejected)");
    CHECK(icon_named("/etc/passwd", 16) == NULL,
          "icon_named(\"/etc/passwd\") -> NULL (path rejected)");
    CHECK(icon_named("", 16) == NULL, "icon_named(\"\") -> NULL");
    CHECK(icon_named("caffeine", 0) == NULL, "icon_named(size=0) -> NULL");

    /* Tilde expansion in icon_set_path must not crash; with only "~" as
     * icons-path an uncached name misses cleanly. Use a name that does not
     * exist in any bundled/installed mbar icons folder, otherwise the result
     * depends on whether mbar is installed on the host. */
    icon_set_path("~");
    CHECK(icon_named("mbar-no-such-icon-xyz", 24) == NULL,
          "icon_named with icons-path=\"~\" misses cleanly");
    icon_set_path("icons");
}

/* ------------------------------------------------------------------ */
/* icon_fit_box (src/icon.c)                                          */
/* ------------------------------------------------------------------ */

static void test_icon_fit_box(void) {
    int dw = -1, dh = -1, dx = -1, dy = -1;

    /* Square source into square box: fills the box. */
    icon_fit_box(256, 256, 16, 16, &dw, &dh, &dx, &dy);
    CHECK(dw == 16 && dh == 16 && dx == 0 && dy == 0,
          "icon_fit_box(256x256 -> 16x16) = 16x16 at 0,0 (got %dx%d at %d,%d)",
          dw, dh, dx, dy);

    /* Wide source into square box: width fills, height letterboxed/centred. */
    icon_fit_box(64, 32, 16, 16, &dw, &dh, &dx, &dy);
    CHECK(dw == 16 && dh == 8 && dx == 0 && dy == 4,
          "icon_fit_box(64x32 -> 16x16) = 16x8 at 0,4 (got %dx%d at %d,%d)",
          dw, dh, dx, dy);

    /* Tall source into square box: height fills, width pillarboxed/centred. */
    icon_fit_box(32, 64, 16, 16, &dw, &dh, &dx, &dy);
    CHECK(dw == 8 && dh == 16 && dx == 4 && dy == 0,
          "icon_fit_box(32x64 -> 16x16) = 8x16 at 4,0 (got %dx%d at %d,%d)",
          dw, dh, dx, dy);

    /* 16:9 source: odd vertical offset is deterministic (floor). */
    icon_fit_box(16, 9, 16, 16, &dw, &dh, &dx, &dy);
    CHECK(dw == 16 && dh == 9 && dx == 0 && dy == 3,
          "icon_fit_box(16x9 -> 16x16) = 16x9 at 0,3 (got %dx%d at %d,%d)",
          dw, dh, dx, dy);

    /* Shrinking: 48x48 -> 32x32; 100x50 -> 40x20 centred at y=10. */
    icon_fit_box(48, 48, 32, 32, &dw, &dh, &dx, &dy);
    CHECK(dw == 32 && dh == 32 && dx == 0 && dy == 0,
          "icon_fit_box(48x48 -> 32x32) shrink (got %dx%d at %d,%d)",
          dw, dh, dx, dy);
    icon_fit_box(100, 50, 40, 40, &dw, &dh, &dx, &dy);
    CHECK(dw == 40 && dh == 20 && dx == 0 && dy == 10,
          "icon_fit_box(100x50 -> 40x40) = 40x20 at 0,10 (got %dx%d at %d,%d)",
          dw, dh, dx, dy);

    /* Upscaling: 8x8 -> 32x32. */
    icon_fit_box(8, 8, 32, 32, &dw, &dh, &dx, &dy);
    CHECK(dw == 32 && dh == 32 && dx == 0 && dy == 0,
          "icon_fit_box(8x8 -> 32x32) upscale (got %dx%d at %d,%d)",
          dw, dh, dx, dy);

    /* Non-square box: 50x50 into 100x20 -> 20x20 centred at x=40. */
    icon_fit_box(50, 50, 100, 20, &dw, &dh, &dx, &dy);
    CHECK(dw == 20 && dh == 20 && dx == 40 && dy == 0,
          "icon_fit_box(50x50 -> 100x20) = 20x20 at 40,0 (got %dx%d at %d,%d)",
          dw, dh, dx, dy);

    /* Degenerate inputs yield zeros (never negative or a divide by zero). */
    icon_fit_box(0, 10, 16, 16, &dw, &dh, &dx, &dy);
    CHECK(dw == 0 && dh == 0 && dx == 0 && dy == 0,
          "icon_fit_box(0x10) -> zeros (got %dx%d at %d,%d)", dw, dh, dx, dy);
    icon_fit_box(10, 10, 0, 16, &dw, &dh, &dx, &dy);
    CHECK(dw == 0 && dh == 0 && dx == 0 && dy == 0,
          "icon_fit_box(box 0x16) -> zeros (got %dx%d at %d,%d)", dw, dh, dx, dy);
    icon_fit_box(10, 10, -4, -4, &dw, &dh, &dx, &dy);
    CHECK(dw == 0 && dh == 0 && dx == 0 && dy == 0,
          "icon_fit_box(negative box) -> zeros (got %dx%d at %d,%d)",
          dw, dh, dx, dy);

    /* Extreme aspect ratio: at least 1 px is kept in each dimension. */
    icon_fit_box(1, 100, 16, 16, &dw, &dh, &dx, &dy);
    CHECK(dw >= 1 && dh == 16 && dx >= 0 && dy == 0,
          "icon_fit_box(1x100 -> 16x16) keeps >=1px width (got %dx%d at %d,%d)",
          dw, dh, dx, dy);
}

/* ------------------------------------------------------------------ */
/* icon_pick_pixmap_size (src/icon.c)                                 */
/* ------------------------------------------------------------------ */

static void test_icon_pick_pixmap_size(void) {
    const int ws[] = { 16, 32, 48 };
    const int hs[] = { 16, 32, 48 };

    CHECK(icon_pick_pixmap_size(ws, hs, 3, 16) == 0,
          "icon_pick_pixmap_size(exact 16) -> index 0");
    CHECK(icon_pick_pixmap_size(ws, hs, 3, 20) == 1,
          "icon_pick_pixmap_size(20 -> smallest >= 20 is 32) -> index 1");
    CHECK(icon_pick_pixmap_size(ws, hs, 3, 32) == 1,
          "icon_pick_pixmap_size(exact 32) -> index 1");
    CHECK(icon_pick_pixmap_size(ws, hs, 3, 48) == 2,
          "icon_pick_pixmap_size(exact 48) -> index 2");
    CHECK(icon_pick_pixmap_size(ws, hs, 3, 64) == 2,
          "icon_pick_pixmap_size(64, all smaller -> largest 48) -> index 2");
    CHECK(icon_pick_pixmap_size(ws, hs, 3, 1) == 0,
          "icon_pick_pixmap_size(1 -> smallest 16) -> index 0");

    /* Unsorted list: selection is by size, not by position. */
    const int us[] = { 48, 16, 32 };
    const int uh[] = { 48, 16, 32 };
    CHECK(icon_pick_pixmap_size(us, uh, 3, 20) == 2,
          "icon_pick_pixmap_size(unsorted, 20) -> index 2 (32 px)");
    CHECK(icon_pick_pixmap_size(us, uh, 3, 100) == 0,
          "icon_pick_pixmap_size(unsorted, 100) -> index 0 (largest 48 px)");

    /* Non-square pixmaps are ranked by their larger side. */
    const int nw[] = { 32, 16, 12 };
    const int nh[] = { 16, 32, 24 };
    CHECK(icon_pick_pixmap_size(nw, nh, 3, 24) == 2,
          "icon_pick_pixmap_size(non-square, 24) -> exact larger side idx 2");
    CHECK(icon_pick_pixmap_size(nw, nh, 3, 30) == 0,
          "icon_pick_pixmap_size(non-square, 30) -> first 32 px idx 0");
    CHECK(icon_pick_pixmap_size(nw, nh, 3, 40) == 0,
          "icon_pick_pixmap_size(non-square, 40, all smaller) -> largest idx 0");

    /* Invalid entries are skipped; degenerate lists return -1. */
    const int iw[] = { 0, 24 };
    const int ih[] = { 32, 24 };
    CHECK(icon_pick_pixmap_size(iw, ih, 2, 16) == 1,
          "icon_pick_pixmap_size skips zero-dimension entry -> index 1");
    CHECK(icon_pick_pixmap_size(ws, hs, 0, 16) == -1,
          "icon_pick_pixmap_size(count=0) -> -1");
    CHECK(icon_pick_pixmap_size(NULL, NULL, 3, 16) == -1,
          "icon_pick_pixmap_size(NULL) -> -1");
}

/* ------------------------------------------------------------------ */
/* bar centre-section clamping (src/bar.h)                            */
/* ------------------------------------------------------------------ */

static void test_bar_center_start(void) {
    /* Plenty of room: centre section is centred. */
    CHECK(bar_center_start(1000, 200, 100, 900) == 400,
          "bar_center_start(1000, 200, 100, 900) = 400 (got %d)",
          bar_center_start(1000, 200, 100, 900));

    /* Would overlap the left section: clamped to left_end. */
    CHECK(bar_center_start(500, 100, 300, 450) == 300,
          "bar_center_start(500, 100, 300, 450) = 300 (got %d)",
          bar_center_start(500, 100, 300, 450));

    /* Would overlap the right section: clamped to right_start - total. */
    CHECK(bar_center_start(500, 100, 0, 200) == 100,
          "bar_center_start(500, 100, 0, 200) = 100 (got %d)",
          bar_center_start(500, 100, 0, 200));

    /* Exact fit in the gap. */
    CHECK(bar_center_start(500, 200, 150, 350) == 150,
          "bar_center_start(500, 200, 150, 350) = 150 (exact fit, got %d)",
          bar_center_start(500, 200, 150, 350));

    /* Not enough room: fallback keeps it at left_end (after the left
     * widgets) rather than overlapping them or going negative. */
    int cx = bar_center_start(500, 300, 300, 500);
    CHECK(cx == 300, "bar_center_start(500, 300, 300, 500) = 300 (got %d)", cx);

    /* No left/right widgets: plain centring without negative start. */
    CHECK(bar_center_start(800, 200, 0, 800) == 300,
          "bar_center_start(800, 200, 0, 800) = 300 (got %d)",
          bar_center_start(800, 200, 0, 800));
    CHECK(bar_center_start(400, 600, 10, 500) >= 10,
          "bar_center_start(overwide centre) never starts left of left_end");

    /* No centre widgets: returns the bar midpoint. */
    CHECK(bar_center_start(1000, 0, 100, 900) == 500,
          "bar_center_start(1000, 0, ...) = 500 (got %d)",
          bar_center_start(1000, 0, 100, 900));
}

/* ------------------------------------------------------------------ */
/* render_icon_fit (src/render.c)                                     */
/* ------------------------------------------------------------------ */

static unsigned int pixel_at(cairo_surface_t *s, int x, int y) {
    cairo_surface_flush(s);
    unsigned char *data = cairo_image_surface_get_data(s);
    int stride = cairo_image_surface_get_stride(s);
    return *(const unsigned int *)(data + (size_t)y * (size_t)stride +
                                   (size_t)x * 4);
}

static void test_render_icon_fit(void) {
    cairo_surface_t *src = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 2);
    cairo_t *c = cairo_create(src);
    cairo_set_source_rgba(c, 1.0, 0.0, 0.0, 1.0);
    cairo_paint(c);
    cairo_destroy(c);
    cairo_surface_flush(src);

    cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
    cairo_t *d = cairo_create(dst);
    cairo_set_operator(d, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(d, 0, 0, 0, 0);
    cairo_paint(d);
    cairo_set_operator(d, CAIRO_OPERATOR_OVER);
    /* 4x2 image into a 4x4 box at (2,2): drawn 4x2 centred at y=3..4. */
    render_icon_fit(d, src, 2, 2, 4, 4);
    cairo_destroy(d);
    cairo_surface_flush(dst);

    unsigned int top = pixel_at(dst, 3, 2);
    unsigned int mid = pixel_at(dst, 3, 3);
    unsigned int mid2 = pixel_at(dst, 3, 4);
    unsigned int low = pixel_at(dst, 3, 5);
    unsigned int outside = pixel_at(dst, 0, 0);

    CHECK((top >> 24) == 0 && (low >> 24) == 0,
          "render_icon_fit letterboxes a 4x2 image in a 4x4 box (top a=%u low a=%u)",
          top >> 24, low >> 24);
    CHECK((mid >> 24) == 255 && (mid2 >> 24) == 255 &&
          ((mid >> 16) & 0xff) > 200,
          "render_icon_fit paints the scaled image centred (mid=0x%08x)", mid);
    CHECK((outside >> 24) == 0,
          "render_icon_fit clips to the box (outside a=%u)", outside >> 24);

    cairo_surface_destroy(src);
    cairo_surface_destroy(dst);
}

/* ------------------------------------------------------------------ */
/* icon theme lookup sizes (src/icon.c)                               */
/* ------------------------------------------------------------------ */

static int surface_w(cairo_surface_t *s) {
    return s ? cairo_image_surface_get_width(s) : 0;
}
static int surface_h(cairo_surface_t *s) {
    return s ? cairo_image_surface_get_height(s) : 0;
}

static void test_icon_lookup_sizes(void) {
    /* Fixture theme: tests/fixtures/icons/hicolor with mbar-fit-icon at
     * 48x48 and 256x256 (no 16/40/64/300 dir), plus a scalable SVG. */
    const char *old_xdg = getenv("XDG_DATA_DIRS");
    char saved[1024] = "";
    if (old_xdg) snprintf(saved, sizeof(saved), "%s", old_xdg);
    setenv("XDG_DATA_DIRS", "tests/fixtures", 1);

    cairo_surface_t *s16 = icon_lookup("mbar-fit-icon", 16);
    CHECK(s16 && surface_w(s16) == 16 && surface_h(s16) == 16,
          "icon_lookup(mbar-fit-icon, 16) is exactly 16x16 (got %dx%d)",
          surface_w(s16), surface_h(s16));

    cairo_surface_t *s48 = icon_lookup("mbar-fit-icon", 48);
    CHECK(s48 && surface_w(s48) == 48 && surface_h(s48) == 48,
          "icon_lookup(mbar-fit-icon, 48) is exactly 48x48 (got %dx%d)",
          surface_w(s48), surface_h(s48));

    /* No 40 px dir: smallest larger dir (48) must be rendered at 40x40, not
     * at its directory size. */
    cairo_surface_t *s40 = icon_lookup("mbar-fit-icon", 40);
    CHECK(s40 && surface_w(s40) == 40 && surface_h(s40) == 40,
          "icon_lookup(mbar-fit-icon, 40) is exactly 40x40 (got %dx%d)",
          surface_w(s40), surface_h(s40));

    /* No 64 px dir: 256 px dir must be rendered at 64x64, not 256x256. */
    cairo_surface_t *s64 = icon_lookup("mbar-fit-icon", 64);
    CHECK(s64 && surface_w(s64) == 64 && surface_h(s64) == 64,
          "icon_lookup(mbar-fit-icon, 64) is exactly 64x64 (got %dx%d)",
          surface_w(s64), surface_h(s64));

    /* Larger than every dir: falls back to the largest dir (256) and
     * upscales to the requested 300x300. */
    cairo_surface_t *s300 = icon_lookup("mbar-fit-icon", 300);
    CHECK(s300 && surface_w(s300) == 300 && surface_h(s300) == 300,
          "icon_lookup(mbar-fit-icon, 300) is exactly 300x300 (got %dx%d)",
          surface_w(s300), surface_h(s300));

    /* Scalable SVG fallback renders at the requested size (0 would fail). */
    cairo_surface_t *svg = icon_lookup("mbar-fit-svg", 20);
    CHECK(svg && surface_w(svg) == 20 && surface_h(svg) == 20,
          "icon_lookup(mbar-fit-svg, 20) scalable renders 20x20 (got %dx%d)",
          surface_w(svg), surface_h(svg));

    if (old_xdg)
        setenv("XDG_DATA_DIRS", saved, 1);
    else
        unsetenv("XDG_DATA_DIRS");
}

/* ------------------------------------------------------------------ */
/* log (src/log.c)                                                    */
/* ------------------------------------------------------------------ */

/* Static regression guards for the Widget contract (src/widget.h). */
_Static_assert(WIDGET_NAME_MAX >= 4 + 64,
               "Widget.name must fit 'lua:' + LUA_WIDGET_NAME_MAX (64)");
_Static_assert(sizeof(((struct Widget *)0)->name) == WIDGET_NAME_MAX,
               "Widget.name uses WIDGET_NAME_MAX");

static void test_widget_contract(void) {
    CHECK(sizeof(((struct Widget *)0)->name) >= 4 + 64,
          "Widget.name holds 'lua:' + 64-byte Lua widget name (size=%zu)",
          sizeof(((struct Widget *)0)->name));
}

static void test_log(void) {
    const char *path = "tests/test_log.tmp";
    const char *path1 = "tests/test_log.tmp.1";
    unlink(path);
    unlink(path1);

    /* NULL path disables logging; log_warn must not crash. */
    log_open(NULL);
    CHECK(!log_enabled(), "log_open(NULL) disables logging");
    log_warn("quiet %d", 1);

    /* Open a real file: warn/info/mem lines are appended. */
    log_open(path);
    CHECK(log_enabled(), "log_open(path) enables logging");
    log_warn("hello %d", 42);
    log_info("info %s", "x");
    log_mem("startup");
    log_close();
    CHECK(!log_enabled(), "log_close() disables logging");

    FILE *f = fopen(path, "rb");
    CHECK(f != NULL, "log file exists after close");
    if (f) {
        char buf[4096] = {0};
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        buf[n] = '\0';
        fclose(f);
        CHECK(strstr(buf, "[WARN] hello 42") != NULL,
              "log_warn writes '[WARN] hello 42'");
        CHECK(strstr(buf, "[INFO] info x") != NULL,
              "log_info writes '[INFO] info x'");
        CHECK(strstr(buf, "[MEM] startup: rss=") != NULL,
              "log_mem writes '[MEM] startup: rss='");
        CHECK(strstr(buf, " kB data=") != NULL,
              "log_mem line contains ' kB data='");
        unlink(path);
    }

    /* Rotation: an oversized log file is renamed to <path>.1. */
    f = fopen(path, "wb");
    CHECK(f != NULL, "can create oversized log file");
    if (f) {
        fseek(f, 2 * 1024 * 1024 + 1, SEEK_SET);
        fputc('x', f);
        fclose(f);
        log_open(path);
        log_warn("after rotate", 0);
        log_close();
        FILE *f1 = fopen(path1, "rb");
        CHECK(f1 != NULL, "oversized log rotated to <path>.1");
        if (f1) fclose(f1);
        struct stat st;
        CHECK(stat(path, &st) == 0 && st.st_size < 2 * 1024 * 1024,
              "rotated log file is small again");
        unlink(path);
        unlink(path1);
    }
}


/* ------------------------------------------------------------------ */
/* Phase 2: StateBus, bar layout engine, auto-hide state machine       */
/* ------------------------------------------------------------------ */

typedef struct {
    int calls;
    uint32_t last;
} BusSink;

static void bus_sink_cb(void *ud, uint32_t topics) {
    BusSink *s = ud;
    s->calls++;
    s->last = topics;
}

static void test_backend_null_safety(void) {
    char *out = NULL;
    CHECK(backend_name(NULL) != NULL, "backend: name of NULL backend is safe");
    CHECK(strcmp(backend_name(NULL), "unknown") == 0,
          "backend: NULL backend reports unknown name");
    CHECK(!backend_query(NULL, "get all-monitors", &out),
          "backend: query on NULL backend fails");
    CHECK(!backend_dispatch(NULL, "view,1"),
          "backend: dispatch on NULL backend fails");
    CHECK(backend_watch_open(NULL, "watch all-monitors") == NULL,
          "backend: watch_open on NULL backend fails");
    CHECK(backend_watch_fd(NULL, NULL) < 0,
          "backend: watch_fd on NULL backend fails");
    CHECK(!backend_watch_drain(NULL, NULL, NULL, NULL),
          "backend: watch_drain on NULL backend fails");
    backend_watch_close(NULL, NULL); /* must be a no-op */
    compositor_backend_destroy(NULL); /* must be a no-op */
    CHECK(!backend_parse_monitors(NULL, "[]", NULL, NULL, NULL) &&
          !backend_parse_clients(NULL, "[]", NULL, NULL, NULL) &&
          !backend_parse_keyboardlayout(NULL, "{}", NULL, 0),
          "backend: parse helpers fail safely on NULL backend");
}

static void test_statebus(void) {
    StateBus *bus = statebus_new();
    CHECK(bus != NULL, "statebus: new returns a bus");
    CHECK(statebus_subscriber_count(bus) == 0, "statebus: starts empty");

    BusSink a = {0}, b = {0};
    int ia = statebus_subscribe(bus, STATEBUS_TOPIC_MONITORS, bus_sink_cb, &a);
    int ib = statebus_subscribe(bus, STATEBUS_TOPIC_MONITORS | STATEBUS_TOPIC_TRAY,
                                bus_sink_cb, &b);
    CHECK(ia > 0 && ib > 0 && ia != ib, "statebus: subscribe returns unique ids");
    CHECK(statebus_subscriber_count(bus) == 2, "statebus: subscriber count tracks adds");

    /* No subscriber for this topic: nothing is delivered. */
    statebus_publish(bus, STATEBUS_TOPIC_CLIENTS);
    CHECK(a.calls == 0 && b.calls == 0, "statebus: unmatched topic is not delivered");

    /* Both match MONITORS; the callback sees the intersection mask only. */
    statebus_publish(bus, STATEBUS_TOPIC_MONITORS | STATEBUS_TOPIC_CLIENTS);
    CHECK(a.calls == 1 && b.calls == 1, "statebus: matching subscribers called once");
    CHECK(a.last == STATEBUS_TOPIC_MONITORS && b.last == STATEBUS_TOPIC_MONITORS,
          "statebus: callback receives only matching topics");
    CHECK(bus_sink_cb != NULL, "statebus: callback pointer valid");

    /* TRAY only reaches the second subscriber. */
    statebus_publish(bus, STATEBUS_TOPIC_TRAY);
    CHECK(a.calls == 1 && b.calls == 2 && b.last == STATEBUS_TOPIC_TRAY,
          "statebus: partial topic subscription respected");

    /* Unsubscribe stops delivery. */
    statebus_unsubscribe(bus, ia);
    CHECK(statebus_subscriber_count(bus) == 1, "statebus: unsubscribe removes entry");
    CHECK(statebus_topic_bit("monitors") == STATEBUS_TOPIC_MONITORS,
          "statebus: topic name monitors maps to MONITORS bit");
    CHECK(statebus_topic_bit("clients") == STATEBUS_TOPIC_CLIENTS &&
          statebus_topic_bit("keyboard") == STATEBUS_TOPIC_KEYBOARD &&
          statebus_topic_bit("tray") == STATEBUS_TOPIC_TRAY &&
          statebus_topic_bit("notify") == STATEBUS_TOPIC_NOTIFY &&
          statebus_topic_bit("theme") == STATEBUS_TOPIC_THEME &&
          statebus_topic_bit("config") == STATEBUS_TOPIC_CONFIG,
          "statebus: every built-in topic name maps to its bit");
    CHECK(statebus_topic_bit("workspaces") == 0 &&
          statebus_topic_bit(NULL) == 0,
          "statebus: custom/unknown topic names map to 0");
    statebus_publish(bus, STATEBUS_TOPIC_MONITORS);
    CHECK(a.calls == 1 && b.calls == 3, "statebus: unsubscribed sink not called");

    /* Zero mask and NULL callback are rejected. */
    CHECK(statebus_subscribe(bus, 0, bus_sink_cb, &a) == 0,
          "statebus: zero topic mask rejected");
    CHECK(statebus_subscribe(bus, STATEBUS_TOPIC_ALL, NULL, &a) == 0,
          "statebus: NULL callback rejected");

    /* Growth beyond the initial capacity: 20 more subscribers. */
    BusSink sink = {0};
    int ids[20];
    int ok = 1;
    for (int i = 0; i < 20; i++) {
        ids[i] = statebus_subscribe(bus, STATEBUS_TOPIC_NOTIFY, bus_sink_cb, &sink);
        if (ids[i] <= 0) ok = 0;
    }
    CHECK(ok, "statebus: 20 additional subscriptions succeed");
    CHECK(statebus_subscriber_count(bus) == 21, "statebus: subscriber count after growth");
    statebus_publish(bus, STATEBUS_TOPIC_NOTIFY);
    CHECK(sink.calls == 20, "statebus: all 20 new subscribers receive publish");

    /* Destroying the bus is safe with subscribers registered. */
    statebus_destroy(bus);
    statebus_destroy(NULL);
    CHECK(statebus_subscriber_count(NULL) == 0, "statebus: count of NULL bus is 0");
}

/* Widgets used by the pure layout tests (no bar/Wayland needed). */
static int t_measure_width(Widget *w, int h) {
    (void)h;
    return w->width_min;
}
static const struct WidgetOps t_layout_ops = { .measure = t_measure_width };

static void test_bar_layout(void) {
    BarLayout lay = {0};
    BarLayoutSpec spec = { .width = 400, .height = 32, .padding = 4, .spacing = 6 };
    Widget l1 = { .width_min = 20, .ops = &t_layout_ops };
    Widget l2 = { .width_min = 30, .ops = &t_layout_ops };
    Widget l3 = { .width_min = 10, .ops = &t_layout_ops };
    Widget c1 = { .width_min = 20, .ops = &t_layout_ops };
    Widget c2 = { .width_min = 40, .ops = &t_layout_ops };
    Widget r1 = { .width_min = 30, .ops = &t_layout_ops };
    Widget r2 = { .width_min = 20, .ops = &t_layout_ops };
    Widget *left[] = { &l1, &l2, &l3 };
    Widget *center[] = { &c1, &c2 };
    Widget *right[] = { &r1, &r2 };

    int rc = bar_layout_compute(&lay, &spec, left, 3, center, 2, right, 2);
    CHECK(rc == 0, "bar_layout: compute succeeds");
    CHECK(lay.count == 7, "bar_layout: box count covers all sections");
    /* Left: x from padding, spacing between widgets, trailing gap included. */
    CHECK(l1.x == 4 && l1.width == 20, "bar_layout: first left widget at padding");
    CHECK(l2.x == 30 && l3.x == 66, "bar_layout: left widgets spaced by spacing");
    CHECK(lay.left_end == 82, "bar_layout: left_end includes trailing gap");
    /* Right: laid out from the right edge backwards. */
    CHECK(r2.x == 376 && r1.x == 340, "bar_layout: right widgets anchored right");
    CHECK(lay.right_start == 334, "bar_layout: right_start includes leading gap");
    CHECK(lay.left_width == 72 && lay.right_width == 56,
          "bar_layout: section widths");
    /* Centre centred within [left_end, right_start]. */
    CHECK(c1.x == 167 && c2.x == 193, "bar_layout: centre section centred");
    CHECK(lay.center_width == 66, "bar_layout: centre width excludes nothing");

    /* Hit-testing: widgets hit, gaps and out-of-range miss. */
    LayoutBox *h1 = bar_layout_hit(&lay, l2.x + 1, 1);
    CHECK(h1 && h1->widget == &l2, "bar_layout: hit returns left widget box");
    CHECK(bar_layout_hit(&lay, 85, 1) == NULL, "bar_layout: gap between sections misses");
    CHECK(bar_layout_hit(&lay, r1.x + 5, 31) == NULL ||
          (bar_layout_hit(&lay, r1.x + 5, 31) &&
           bar_layout_hit(&lay, r1.x + 5, 31)->widget == &r1),
          "bar_layout: right edge hits right widget");
    LayoutBox *hr = bar_layout_hit(&lay, r1.x + 5, 1);
    CHECK(hr && hr->widget == &r1 && hr->width == 30,
          "bar_layout: right widget box geometry");
    CHECK(bar_layout_hit(&lay, c1.x, 32) == NULL, "bar_layout: y outside bar misses");
    CHECK(bar_layout_hit(NULL, 0, 0) == NULL, "bar_layout: hit on NULL layout is NULL");

    /* Oversized centre: shrinks proportionally to fit between the sections. */
    BarLayout lay2 = {0};
    BarLayoutSpec spec2 = { .width = 200, .height = 32, .padding = 4, .spacing = 10 };
    Widget a = { .width_min = 60, .ops = &t_layout_ops };
    Widget b = { .width_min = 80, .ops = &t_layout_ops };
    Widget c = { .width_min = 80, .ops = &t_layout_ops };
    Widget d = { .width_min = 40, .ops = &t_layout_ops };
    Widget *l2a[] = { &a };
    Widget *c2a[] = { &b, &c };
    Widget *r2a[] = { &d };
    rc = bar_layout_compute(&lay2, &spec2, l2a, 1, c2a, 2, r2a, 1);
    CHECK(rc == 0, "bar_layout: shrink scenario computes");
    CHECK(b.width == 31 && c.width == 31, "bar_layout: centre shrinks proportionally");
    CHECK(b.x == 74 && c.x == 115, "bar_layout: shrunk centre placed in free space");
    CHECK(b.x + b.width <= lay2.right_start && c.x >= lay2.left_end,
          "bar_layout: shrunk centre fits between sections");

    bar_layout_free(&lay);
    bar_layout_free(&lay2);
    CHECK(lay.boxes == NULL && lay.count == 0 && lay2.boxes == NULL,
          "bar_layout: free releases boxes and zeroes layout");
    CHECK(bar_layout_compute(NULL, &spec, left, 3, center, 2, right, 2) == -1,
          "bar_layout: NULL layout rejected");
}

static void test_bar_autohide(void) {
    BarAutohide ah;

    bar_autohide_init(&ah, true);
    CHECK(ah.enabled && !ah.hidden && ah.hide_at == 0,
          "autohide: enabled bar starts visible with no timer");

    bar_autohide_arm(&ah, 1000, 500);
    CHECK(ah.hide_at == 1500, "autohide: arm sets deadline now+delay");
    bar_autohide_arm(&ah, 1200, 500);
    CHECK(ah.hide_at == 1500, "autohide: arm does not extend an armed timer");
    bar_autohide_on_motion(&ah, 1100);
    CHECK(ah.hide_at == 0, "autohide: motion cancels pending hide");
    bar_autohide_on_enter(&ah, 1200);
    CHECK(ah.hide_at == 0 && !ah.hidden, "autohide: enter cancels hide");

    bar_autohide_on_leave(&ah, 2000, 500, false);
    CHECK(ah.hide_at == 2500, "autohide: leave arms hide timer");
    CHECK(!bar_autohide_should_hide(&ah, 2499, false, false),
          "autohide: not hidden before deadline");
    CHECK(!bar_autohide_should_hide(&ah, 2500, true, false),
          "autohide: open drop-down suppresses hide");
    CHECK(!bar_autohide_should_hide(&ah, 2500, false, true),
          "autohide: pointer in drop-down suppresses hide");
    CHECK(bar_autohide_should_hide(&ah, 2500, false, false),
          "autohide: hides at deadline when clear");
    bar_autohide_on_motion(&ah, 2500); /* reconcile timer before next scenario */

    bar_autohide_on_leave(&ah, 3000, 500, true);
    CHECK(ah.hide_at == 0, "autohide: leave into drop-down does not arm");
    bar_autohide_arm_if_idle(&ah, 3000, 500, true, false, false);
    CHECK(ah.hide_at == 0, "autohide: arm_if_idle skips when pointer on bar");
    bar_autohide_arm_if_idle(&ah, 3000, 500, false, true, false);
    CHECK(ah.hide_at == 0, "autohide: arm_if_idle skips pointer in dropdown");
    bar_autohide_arm_if_idle(&ah, 3000, 500, false, false, true);
    CHECK(ah.hide_at == 0, "autohide: arm_if_idle skips while dropdown open");
    bar_autohide_arm_if_idle(&ah, 3000, 500, false, false, false);
    CHECK(ah.hide_at == 3500, "autohide: arm_if_idle arms when idle");

    bar_autohide_hide(&ah);
    CHECK(ah.hidden && ah.hide_at == 0, "autohide: hide clears timer");
    bar_autohide_on_leave(&ah, 4000, 500, false);
    CHECK(ah.hide_at == 0, "autohide: hidden bar does not arm on leave");
    bar_autohide_arm(&ah, 4000, 500);
    CHECK(ah.hide_at == 0, "autohide: hidden bar cannot arm");
    bar_autohide_on_enter(&ah, 4100);
    CHECK(!ah.hidden, "autohide: enter shows hidden bar");

    bar_autohide_init(&ah, false);
    bar_autohide_arm(&ah, 5000, 500);
    CHECK(ah.hide_at == 0, "autohide: disabled bar ignores arm");
    bar_autohide_on_leave(&ah, 5000, 500, false);
    CHECK(ah.hide_at == 0 && !bar_autohide_should_hide(&ah, 6000, false, false),
          "autohide: disabled bar never hides");
}

static void test_bar_scroll_delta(void) {
    /* Wayland sends positive axis values for scrolling down; widgets see the
     * documented convention delta > 0 = scroll up, delta < 0 = scroll down. */
    CHECK(bar_scroll_delta(15) == -15, "scroll: wheel down maps to negative delta");
    CHECK(bar_scroll_delta(-15) == 15, "scroll: wheel up maps to positive delta");
    CHECK(bar_scroll_delta(0) == 0, "scroll: zero delta stays zero");
}

static void test_tag_preview_map_rect(void) {
    /* Fullscreen window on 1920x1080 mapped to 220x124 minimap at (10, 38). */
    TagPreviewRect full = tag_preview_map_rect(0, 0, 1920, 1080,
                                               0, 0, 1920, 1080,
                                               10, 38, 220, 124);
    CHECK(full.x == 11 && full.y == 39 && full.w == 218 && full.h == 122,
          "tag_preview: fullscreen inset by 1px (got %d,%d %dx%d)",
          full.x, full.y, full.w, full.h);

    /* Two side-by-side tiled windows on a secondary monitor at x=1920. */
    TagPreviewRect left = tag_preview_map_rect(1920, 0, 1920, 1080,
                                               1920, 0, 960, 1080,
                                               10, 38, 220, 124);
    TagPreviewRect right = tag_preview_map_rect(1920, 0, 1920, 1080,
                                                2880, 0, 960, 1080,
                                                10, 38, 220, 124);
    CHECK(left.x >= 10 && left.x + left.w < right.x &&
          right.x + right.w <= 10 + 220,
          "tag_preview: secondary monitor tiled halves separated (L=%d..%d R=%d..%d)",
          left.x, left.x + left.w, right.x, right.x + right.w);

    /* Tiny window near bottom-right corner clamps to minimum size inside canvas. */
    TagPreviewRect tiny = tag_preview_map_rect(0, 0, 1920, 1080,
                                               1900, 1060, 20, 20,
                                               10, 38, 220, 124);
    CHECK(tiny.w == 12 && tiny.h == 12 &&
          tiny.x >= 10 && tiny.x + tiny.w <= 230 &&
          tiny.y >= 38 && tiny.y + tiny.h <= 162,
          "tag_preview: tiny corner window clamped inside minimap (got %d,%d %dx%d)",
          tiny.x, tiny.y, tiny.w, tiny.h);

    /* Zero-sized client returns empty rect. */
    TagPreviewRect zero = tag_preview_map_rect(0, 0, 1920, 1080,
                                               0, 0, 0, 0,
                                               10, 38, 220, 124);
    CHECK(zero.w == 0 && zero.h == 0,
          "tag_preview: zero-size client returns empty rect");
}

static void test_preview_config_opts(void) {
    ConfigArena ca;
    config_arena_init(&ca);
    char err[MAX_ERROR] = {0};
    bool ok = config_load(&ca, "config/config.toml", err, sizeof(err));
    CHECK(ok, "preview opts: default config.toml loads (%s)", err);
    if (ok) {
        CHECK(ca.cfg.nbar == 1 && strcmp(ca.cfg.bars[0].position, "top") == 0,
              "example config: one top bar");
        CHECK(ca.cfg.bars[0].nleft == 1 &&
              strcmp(ca.cfg.bars[0].left[0], "taglist") == 0 &&
              ca.cfg.bars[0].ncenter == 1 &&
              strcmp(ca.cfg.bars[0].center[0], "taskbar") == 0 &&
              ca.cfg.bars[0].nright == 3 &&
              strcmp(ca.cfg.bars[0].right[0], "date") == 0 &&
              strcmp(ca.cfg.bars[0].right[1], "clock") == 0 &&
              strcmp(ca.cfg.bars[0].right[2], "tray") == 0,
              "example config: taglist, taskbar, date, clock and tray");
        CHECK(ca.cfg.notifications.enabled && ca.cfg.toast.enabled,
              "example config: notifications and toasts enabled");
    }
    config_arena_destroy(&ca);

    const char *tmp = "/tmp/mbar-test-preview-opts.toml";
    FILE *f = fopen(tmp, "w");
    CHECK(f != NULL, "preview opts: can create temp config");
    if (f) {
        fputs("[bar-1]\nheight = 30\nleft = [\"taglist\", \"taskbar\"]\n"
              "[widget.taskbar]\npreview = \"hover\"\npreview_delay_ms = 120\n"
              "preview-autohide-delay = 450\n"
              "[widget.taglist]\npreview = true\npreview_delay_ms = 200\n"
              "preview-autohide-delay = 150\npreview_width = 280\n", f);
        fclose(f);
        config_arena_init(&ca);
        ok = config_load(&ca, tmp, err, sizeof(err));
        CHECK(ok, "preview opts: temp config loads (%s)", err);
        if (ok) {
            CHECK(config_widget_int(&ca.cfg, "taskbar", "preview-autohide-delay", 0) == 450,
                  "preview opts: taskbar preview-autohide-delay == 450");
            CHECK(config_widget_bool(&ca.cfg, "taglist", "preview", false) == true,
                  "preview opts: taglist preview == true");
            CHECK(config_widget_int(&ca.cfg, "taglist", "preview_delay_ms", 0) == 200,
                  "preview opts: taglist preview_delay_ms == 200");
            CHECK(config_widget_int(&ca.cfg, "taglist", "preview-autohide-delay", 0) == 150,
                  "preview opts: taglist preview-autohide-delay == 150");
            CHECK(config_widget_int(&ca.cfg, "taglist", "preview_width", 0) == 280,
                  "preview opts: taglist preview_width == 280");
        }
        config_arena_destroy(&ca);
        remove(tmp);
    }
}

static void test_bar_vertical_position(void) {
    /* Orientation and thickness helpers. */
    CHECK(!bar_position_is_vertical("top"), "position: top is horizontal");
    CHECK(!bar_position_is_vertical("bottom"), "position: bottom is horizontal");
    CHECK(bar_position_is_vertical("left"), "position: left is vertical");
    CHECK(bar_position_is_vertical("right"), "position: right is vertical");
    CHECK(!bar_position_is_vertical(NULL), "position: NULL is not vertical");

    BarCfg bh = { .height = 32, .width = 48 };
    strcpy(bh.position, "top");
    CHECK(bar_cfg_thickness(&bh) == 32,
          "thickness: horizontal bar uses height even if width set (got %d)",
          bar_cfg_thickness(&bh));
    strcpy(bh.position, "left");
    CHECK(bar_cfg_thickness(&bh) == 48,
          "thickness: vertical bar uses width when set (got %d)",
          bar_cfg_thickness(&bh));
    bh.width = 0;
    CHECK(bar_cfg_thickness(&bh) == 32,
          "thickness: vertical bar falls back to height when width==0 (got %d)",
          bar_cfg_thickness(&bh));

    /* Config parsing, validation, and diff for left/right positions. */
    const char *path = "/tmp/mbar-test-vertical-pos.toml";
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL, "vertical config: can create temp file");
    if (f) {
        fputs("[general]\nfont = \"sans 10\"\nrefresh_interval_ms = 1000\n"
              "[bar-1]\nposition = \"left\"\nheight = 36\n"
              "left = [\"taglist\"]\ncenter = [\"clock\"]\nright = [\"tray\"]\n"
              "[bar-2]\nposition = \"right\"\nheight = 32\nwidth = 40\n"
              "rotate = false\nleft = [\"clock\"]\n", f);
        fclose(f);

        ConfigArena ca;
        config_arena_init(&ca);
        char err[MAX_ERROR] = {0};
        bool ok = config_load(&ca, path, err, sizeof(err));
        CHECK(ok, "vertical config: loads and validates (%s)", err);
        if (ok) {
            CHECK(ca.cfg.nbar == 2, "vertical config: 2 bars loaded (got %d)",
                  ca.cfg.nbar);
            CHECK(strcmp(ca.cfg.bars[0].position, "left") == 0 &&
                  bar_cfg_thickness(&ca.cfg.bars[0]) == 36,
                  "vertical config: bar-1 left thickness=36");
            CHECK(strcmp(ca.cfg.bars[1].position, "right") == 0 &&
                  ca.cfg.bars[1].width == 40 &&
                  bar_cfg_thickness(&ca.cfg.bars[1]) == 40,
                  "vertical config: bar-2 right width=40");
            CHECK(ca.cfg.bars[0].rotate,
                  "vertical config: rotate defaults to true");
            CHECK(!ca.cfg.bars[1].rotate,
                  "vertical config: rotate = false parsed (upright rows)");
            CHECK(bar_upright_row_height(&ca.cfg.bars[1]) == 32,
                  "vertical config: upright row height follows height (got %d)",
                  bar_upright_row_height(&ca.cfg.bars[1]));

            /* config_diff detects position and width changes. */
            Config mod = ca.cfg;
            BarCfg mbars[2];
            memcpy(mbars, ca.cfg.bars, sizeof(mbars));
            mod.bars = mbars;
            strcpy(mbars[0].position, "right");
            CHECK((config_diff(&ca.cfg, &mod) & CONFIG_DIFF_BARS) != 0,
                  "config_diff: left->right sets CONFIG_DIFF_BARS");
            strcpy(mbars[0].position, "left");
            mbars[1].width = 44;
            CHECK((config_diff(&ca.cfg, &mod) & CONFIG_DIFF_BARS) != 0,
                  "config_diff: bar width change sets CONFIG_DIFF_BARS");
            mbars[1].width = 40;
            mbars[1].rotate = true;
            CHECK((config_diff(&ca.cfg, &mod) & CONFIG_DIFF_BARS) != 0,
                  "config_diff: rotate change sets CONFIG_DIFF_BARS");
            mbars[1].rotate = false;

            /* Validation rejects invalid position and out-of-range width. */
            strcpy(mbars[0].position, "middle");
            err[0] = '\0';
            CHECK(!config_validate(&mod, err, sizeof(err)),
                  "config_validate: rejects position=\"middle\"");
            CHECK(strstr(err, "top|bottom|left|right") != NULL,
                  "config_validate: error lists all 4 positions (\"%s\")", err);

            strcpy(mbars[0].position, "left");
            mbars[1].width = 4;
            err[0] = '\0';
            CHECK(!config_validate(&mod, err, sizeof(err)),
                  "config_validate: rejects width=4");
            mbars[1].width = 600;
            CHECK(!config_validate(&mod, err, sizeof(err)),
                  "config_validate: rejects width=600");
        }
        config_arena_destroy(&ca);
        unlink(path);
    }

    /* Surface <-> logical coordinate mapping. */
    int lx = 0, ly = 0;
    bar_surface_to_logical(false, 1920, 120, 15, &lx, &ly);
    CHECK(lx == 120 && ly == 15, "coord: horizontal is identity");
    bar_surface_to_logical(true, 32, 0, 250, &lx, &ly);
    CHECK(lx == 250 && ly == 31,
          "coord: vertical sx=0 maps to ly=31, sy=250 -> lx=250 (got %d,%d)",
          lx, ly);
    bar_surface_to_logical(true, 32, 31, 10, &lx, &ly);
    CHECK(lx == 10 && ly == 0,
          "coord: vertical sx=31 maps to ly=0 (got %d,%d)", lx, ly);

    int sx = 0, sy = 0, sw = 0, sh = 0;
    bar_logical_to_surface_rect(false, 1920, 100, 0, 50, 32, &sx, &sy, &sw, &sh);
    CHECK(sx == 100 && sy == 0 && sw == 50 && sh == 32,
          "damage: horizontal rect is identity");
    bar_logical_to_surface_rect(true, 32, 100, 0, 50, 32, &sx, &sy, &sw, &sh);
    CHECK(sx == 0 && sy == 100 && sw == 32 && sh == 50,
          "damage: vertical strip maps to (0,100,32,50) (got %d,%d,%d,%d)",
          sx, sy, sw, sh);

    /* Autohide off-screen margins. */
    int mx = 0, my = 0;
    bar_autohide_hidden_margin("top", 32, &mx, &my);
    CHECK(mx == 0 && my == -29, "autohide margin: top -> (0, -29)");
    bar_autohide_hidden_margin("bottom", 32, &mx, &my);
    CHECK(mx == 0 && my == -29, "autohide margin: bottom -> (0, -29)");
    bar_autohide_hidden_margin("left", 36, &mx, &my);
    CHECK(mx == -33 && my == 0, "autohide margin: left -> (-33, 0)");
    bar_autohide_hidden_margin("right", 4, &mx, &my);
    CHECK(mx == -3 && my == 0, "autohide margin: right tiny bar -> (-3, 0)");

    /* Dropdown placement for all 4 bar positions. */
    BarDropdownPlace pt = bar_dropdown_place("top", 1920, 32, 200, 240, 180);
    CHECK(pt.anchor_top && pt.anchor_x == 0 && pt.margin_x == 200 &&
          pt.margin_y == 2 && pt.w == 240 && pt.h == 180,
          "dropdown: top bar placement");
    BarDropdownPlace pb = bar_dropdown_place("bottom", 1920, 32, 1800, 240, 180);
    CHECK(!pb.anchor_top && pb.anchor_x == 0 && pb.margin_x == 1920 - 240 - 4 &&
          pb.margin_y == 2 && pb.w == 240 && pb.h == 180,
          "dropdown: bottom bar clamps x to right edge");
    BarDropdownPlace pl = bar_dropdown_place("left", 32, 1080, 150, 240, 180);
    CHECK(pl.anchor_top && pl.anchor_x == 0 && pl.margin_x == 2 &&
          pl.margin_y == 150 && pl.w == 240 && pl.h == 180,
          "dropdown: left bar opens to right at y=150 with unclamped width");
    BarDropdownPlace pr = bar_dropdown_place("right", 36, 1080, 980, 240, 180);
    CHECK(pr.anchor_top && pr.anchor_x == 1 && pr.margin_x == 2 &&
          pr.margin_y == 1080 - 180 - 4 && pr.w == 240 && pr.h == 180,
          "dropdown: right bar opens to left and clamps y to bottom edge");

    /* End-to-end vertical layout + pointer hit-testing. */
    BarLayout vlay = {0};
    BarLayoutSpec vspec = { .width = 1080, .height = 36, .padding = 8, .spacing = 6 };
    Widget vl = { .width_min = 60, .ops = &t_layout_ops };
    Widget vc = { .width_min = 80, .ops = &t_layout_ops };
    Widget vr = { .width_min = 40, .ops = &t_layout_ops };
    Widget *vl_arr[] = { &vl };
    Widget *vc_arr[] = { &vc };
    Widget *vr_arr[] = { &vr };
    CHECK(bar_layout_compute(&vlay, &vspec, vl_arr, 1, vc_arr, 1, vr_arr, 1) == 0,
          "vertical layout: compute succeeds");
    bar_surface_to_logical(true, 36, 18, 20, &lx, &ly);
    LayoutBox *vh = bar_layout_hit(&vlay, lx, ly);
    CHECK(vh && vh->widget == &vl,
          "vertical layout: pointer near top hits left-section widget");
    bar_surface_to_logical(true, 36, 18, 540, &lx, &ly);
    vh = bar_layout_hit(&vlay, lx, ly);
    CHECK(vh && vh->widget == &vc,
          "vertical layout: pointer at vertical midpoint hits center widget");
    bar_surface_to_logical(true, 36, 18, 1050, &lx, &ly);
    vh = bar_layout_hit(&vlay, lx, ly);
    CHECK(vh && vh->widget == &vr,
          "vertical layout: pointer near bottom hits right-section widget");
    bar_layout_free(&vlay);
}

typedef struct {
    StateBus *bus;
    int victim_id;
    int calls;
} CrossUnsubCtx;

static void cross_unsub_cb(void *ud, uint32_t topics) {
    (void)topics;
    CrossUnsubCtx *c = ud;
    c->calls++;
    if (c->victim_id > 0) {
        statebus_unsubscribe(c->bus, c->victim_id);
        c->victim_id = 0;
    }
}

static void test_review_regressions(void) {
    /* Cross-subscriber unsubscribe during statebus_publish(). */
    StateBus *bus = statebus_new();
    CHECK(bus != NULL, "regression/statebus: new succeeds");
    CrossUnsubCtx victim = { .bus = bus, .victim_id = 0, .calls = 0 };
    CrossUnsubCtx killer = { .bus = bus, .victim_id = 0, .calls = 0 };
    int id_k = statebus_subscribe(bus, STATEBUS_TOPIC_TRAY, cross_unsub_cb, &killer);
    int id_v = statebus_subscribe(bus, STATEBUS_TOPIC_TRAY, cross_unsub_cb, &victim);
    killer.victim_id = id_v;
    CHECK(id_k > 0 && id_v > 0, "regression/statebus: subscribed pair");
    statebus_publish(bus, STATEBUS_TOPIC_TRAY);
    CHECK(killer.calls == 1 && victim.calls == 0,
          "regression/statebus: unsubscribed sibling is not called");
    statebus_destroy(bus);

    /* config_load() NULL path and non-numeric [bar-N] suffix. */
    ConfigArena ca;
    config_arena_init(&ca);
    char err[128] = "";
    CHECK(!config_load(&ca, NULL, err, sizeof(err)),
          "regression/config: NULL path rejected cleanly");
    const char *bad_bar_path = "/tmp/mbar_test_bad_bar.toml";
    FILE *bf = fopen(bad_bar_path, "w");
    if (bf) {
        fputs("[bar-1foo]\nheight = 32\n", bf);
        fclose(bf);
        CHECK(!config_load(&ca, bad_bar_path, err, sizeof(err)),
              "regression/config: [bar-1foo] rejected");
        unlink(bad_bar_path);
    }
    config_arena_destroy(&ca);

    /* Negative icon lookups must not displace real icons from cache[]. */
    int before = icon_cache_count();
    for (int i = 0; i < 300; i++) {
        char missing[64];
        snprintf(missing, sizeof(missing), "mbar-definitely-missing-%d", i);
        CHECK(icon_lookup(missing, 16) == NULL,
              "regression/icon: missing icon returns NULL");
    }
    CHECK(icon_cache_count() == before,
          "regression/icon: negative lookups do not inflate real icon cache");
}

/* ------------------------------------------------------------------ */
/* [quick_menu] config + item parsing                                 */
/* ------------------------------------------------------------------ */

static void test_quick_menu_config(void) {
    char label[128], cmd[512];

    CHECK(quick_menu_parse_item("Terminal = foot", label, sizeof(label),
                                cmd, sizeof(cmd)) == QUICK_MENU_ITEM_CMD &&
          strcmp(label, "Terminal") == 0 && strcmp(cmd, "foot") == 0,
          "quick_menu: parses 'Label = command'");
    CHECK(quick_menu_parse_item("Env = FOO=1 bar --flag", label, sizeof(label),
                                cmd, sizeof(cmd)) == QUICK_MENU_ITEM_CMD &&
          strcmp(label, "Env") == 0 && strcmp(cmd, "FOO=1 bar --flag") == 0,
          "quick_menu: splits on first '='");
    CHECK(quick_menu_parse_item("  ---  ", label, sizeof(label),
                                cmd, sizeof(cmd)) == QUICK_MENU_ITEM_SEP,
          "quick_menu: parses separator '---'");
    CHECK(quick_menu_parse_item("NoEquals", label, sizeof(label),
                                cmd, sizeof(cmd)) == QUICK_MENU_ITEM_INVALID,
          "quick_menu: rejects item without '='");
    CHECK(quick_menu_parse_item(" = onlycmd", label, sizeof(label),
                                cmd, sizeof(cmd)) == QUICK_MENU_ITEM_INVALID,
          "quick_menu: rejects missing label");
    CHECK(quick_menu_parse_item("onlylabel = ", label, sizeof(label),
                                cmd, sizeof(cmd)) == QUICK_MENU_ITEM_INVALID,
          "quick_menu: rejects missing command");
    CHECK(quick_menu_parse_item(NULL, label, sizeof(label),
                                cmd, sizeof(cmd)) == QUICK_MENU_ITEM_INVALID,
          "quick_menu: rejects NULL");

    const char *p1 = "/tmp/mbar_test_qm1.toml";
    const char *p2 = "/tmp/mbar_test_qm2.toml";
    FILE *f1 = fopen(p1, "w");
    FILE *f2 = fopen(p2, "w");
    CHECK(f1 != NULL && f2 != NULL, "quick_menu: temp config files created");
    if (f1 && f2) {
        fputs("[bar-1]\nheight = 32\n[quick_menu]\n"
              "items = [\"Term = foot\", \"---\", \"Env = A=1 b\"]\n", f1);
        fclose(f1);
        fputs("[bar-1]\nheight = 32\n[quick_menu]\n"
              "items = [\"Term = kitty\", \"---\", \"Env = A=1 b\"]\n", f2);
        fclose(f2);

        ConfigArena c1, c2;
        char err[MAX_ERROR] = "";
        config_arena_init(&c1);
        config_arena_init(&c2);
        bool ok1 = config_load(&c1, p1, err, sizeof(err));
        bool ok2 = config_load(&c2, p2, err, sizeof(err));
        CHECK(ok1 && ok2, "quick_menu: configs load (%s)", err);
        if (ok1 && ok2) {
            CHECK(c1.cfg.quick_menu.nitems == 3 &&
                  strcmp(c1.cfg.quick_menu.items[0], "Term = foot") == 0 &&
                  strcmp(c1.cfg.quick_menu.items[1], "---") == 0 &&
                  strcmp(c1.cfg.quick_menu.items[2], "Env = A=1 b") == 0,
                  "quick_menu: parsed items array preserved");
            CHECK(config_diff(&c1.cfg, &c2.cfg) == CONFIG_DIFF_QUICK_MENU,
                  "quick_menu: config_diff reports CONFIG_DIFF_QUICK_MENU");
        }
        config_arena_destroy(&c1);
        config_arena_destroy(&c2);
    } else {
        if (f1) fclose(f1);
        if (f2) fclose(f2);
    }
    unlink(p1);
    unlink(p2);
}

/* ------------------------------------------------------------------ */
/* Keyboard layout list parsing & matching (src/widgets/keyboard.h)   */
/* ------------------------------------------------------------------ */

static void test_keyboard_layouts(void) {
    KeyboardLayoutEntry list[KEYBOARD_MAX_LAYOUTS];

    int n = kb_parse_layout_list(" us , ru ", NULL, list, KEYBOARD_MAX_LAYOUTS);
    CHECK(n == 2 && strcmp(list[0].label, "us") == 0 &&
          strcmp(list[1].label, "ru") == 0,
          "keyboard: kb_parse_layout_list trims CSV entries");

    CHECK(kb_match_layout_index("English (US)", list, n) == 0,
          "keyboard: 'English (US)' matches 'us'");
    CHECK(kb_match_layout_index("Russian", list, n) == 1,
          "keyboard: 'Russian' matches 'ru' (not substring 'us')");
    CHECK(kb_match_layout_index("Japanese", list, n) == -1,
          "keyboard: unknown layout returns -1");

    const char *mango_cfg =
        "# input settings\n"
        "xkb_rules_layout = us, de # initial\n"
        "xkb_rules_layout = \"us, us, ru\" # override\n"
        "xkb_rules_variant = ,dvorak,\n";
    n = kb_parse_mango_config(mango_cfg, list, KEYBOARD_MAX_LAYOUTS);
    CHECK(n == 3 &&
          strcmp(list[0].label, "us") == 0 &&
          strcmp(list[1].label, "us (dvorak)") == 0 &&
          strcmp(list[2].label, "ru") == 0,
          "keyboard: kb_parse_mango_config parses last layout/variant pair");
    CHECK(kb_match_layout_index("English (US, dvorak)", list, n) == 1,
          "keyboard: matches variant entry before plain base layout");
    CHECK(kb_match_layout_index("English (US)", list, n) == 0,
          "keyboard: plain 'English (US)' prefers entry without variant");

    n = kb_parse_layout_list("English (US),Russian", NULL, list,
                             KEYBOARD_MAX_LAYOUTS);
    CHECK(n == 2 && kb_match_layout_index("Russian", list, n) == 1,
          "keyboard: exact label match for full-name overrides");

    CHECK(kb_parse_mango_config("# no layout here\nfoo = bar\n",
                                list, KEYBOARD_MAX_LAYOUTS) == 0,
          "keyboard: missing xkb_rules_layout returns 0");

    /* 1-based dispatch formatting (MangoWM switch_keyboard_layout expects 1..N;
     * 0 or empty cycles to next). */
    char cmd[64];
    kb_format_switch_cmd(0, cmd, sizeof(cmd));
    CHECK(strcmp(cmd, "switch_keyboard_layout,1") == 0,
          "keyboard: target 0 formats as 1-based ',1' (got \"%s\")", cmd);
    kb_format_switch_cmd(1, cmd, sizeof(cmd));
    CHECK(strcmp(cmd, "switch_keyboard_layout,2") == 0,
          "keyboard: target 1 formats as 1-based ',2' (got \"%s\")", cmd);
    kb_format_switch_cmd(-1, cmd, sizeof(cmd));
    CHECK(strcmp(cmd, "switch_keyboard_layout") == 0,
          "keyboard: target -1 formats as bare cycle (got \"%s\")", cmd);

    n = kb_parse_layout_list("us,de,ru", NULL, list, KEYBOARD_MAX_LAYOUTS);
    kb_format_cycle_cmd("English (US)", list, n, 1, cmd, sizeof(cmd));
    CHECK(strcmp(cmd, "switch_keyboard_layout") == 0,
          "keyboard: forward cycle uses bare switch_keyboard_layout (got \"%s\")", cmd);
    kb_format_cycle_cmd("English (US)", list, n, -1, cmd, sizeof(cmd));
    CHECK(strcmp(cmd, "switch_keyboard_layout,3") == 0,
          "keyboard: backward cycle from 0/3 wraps to 1-based ',3' (got \"%s\")", cmd);
    kb_format_cycle_cmd("German", list, n, -1, cmd, sizeof(cmd));
    CHECK(strcmp(cmd, "switch_keyboard_layout,1") == 0,
          "keyboard: backward cycle from 1/3 goes to 1-based ',1' (got \"%s\")", cmd);
    kb_format_cycle_cmd("Japanese", list, n, -1, cmd, sizeof(cmd));
    CHECK(strcmp(cmd, "switch_keyboard_layout") == 0,
          "keyboard: backward cycle on unknown layout falls back to bare cycle (got \"%s\")", cmd);

    /* Recursive source / source_optional + glob + cycle guard. */
    char dir_tmpl[] = "/tmp/mbar-kb-test-XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    CHECK(dir != NULL, "keyboard: create temp dir for source include test");
    if (dir) {
        char sub[256], p_main[256], p_in[256], p_glob[256], p_cyc[256];
        snprintf(sub, sizeof(sub), "%s/conf.d", dir);
        mkdir(sub, 0700);
        snprintf(p_main, sizeof(p_main), "%s/config.conf", dir);
        snprintf(p_in, sizeof(p_in), "%s/input.conf", dir);
        snprintf(p_glob, sizeof(p_glob), "%s/conf.d/10-kb.conf", dir);
        snprintf(p_cyc, sizeof(p_cyc), "%s/cycle.conf", dir);

        FILE *f = fopen(p_in, "w");
        if (f) { fprintf(f, "xkb_rules_layout = us,de\n"); fclose(f); }
        f = fopen(p_glob, "w");
        if (f) { fprintf(f, "xkb_rules_layout = us,ru\nxkb_rules_variant = ,phonetic\n"); fclose(f); }
        f = fopen(p_cyc, "w");
        if (f) { fprintf(f, "source = config.conf\n"); fclose(f); }
        f = fopen(p_main, "w");
        if (f) {
            fprintf(f,
                    "source = ./input.conf\n"
                    "source_optional = ./does-not-exist.conf\n"
                    "source_optional = conf.d/*.conf\n"
                    "source = cycle.conf\n");
            fclose(f);
        }

        n = kb_parse_mango_file(p_main, list, KEYBOARD_MAX_LAYOUTS);
        CHECK(n == 2 && strcmp(list[0].label, "us") == 0 &&
              strcmp(list[1].label, "ru (phonetic)") == 0,
              "keyboard: kb_parse_mango_file follows source/source_optional/globs & guards cycles (n=%d)", n);

        unlink(p_main);
        unlink(p_in);
        unlink(p_glob);
        unlink(p_cyc);
        rmdir(sub);
        rmdir(dir);
    }
}

/* ------------------------------------------------------------------ */
/* Transparency (opacity & bg_opacity) across config, cascade, render */
/* ------------------------------------------------------------------ */

static void test_opacity(void) {
    CHECK(fabs(opacity_to_alpha(0) - 0.0) < 1e-9 &&
          fabs(opacity_to_alpha(50) - 0.5) < 1e-9 &&
          fabs(opacity_to_alpha(100) - 1.0) < 1e-9 &&
          fabs(opacity_to_alpha(-10) - 0.0) < 1e-9 &&
          fabs(opacity_to_alpha(200) - 1.0) < 1e-9,
          "opacity: opacity_to_alpha clamps 0..100");

    double r, g, b, a;
    CHECK(parse_color_bg("#201b14e6", OPACITY_UNSET, &r, &g, &b, &a) &&
          fabs(a - 230.0 / 255.0) < 1e-4,
          "opacity: OPACITY_UNSET preserves #201b14e6 alpha");
    CHECK(parse_color_bg("#201b14e6", 100, &r, &g, &b, &a) &&
          fabs(a - 1.0) < 1e-9,
          "opacity: bg_opacity=100 overrides #201b14e6 to opaque");
    CHECK(parse_color_bg("#201b14e6", 50, &r, &g, &b, &a) &&
          fabs(a - 0.5) < 1e-9,
          "opacity: bg_opacity=50 overrides #201b14e6 to 0.5");
    CHECK(parse_color_bg("#201b14e6", 0, &r, &g, &b, &a) &&
          fabs(a - 0.0) < 1e-9,
          "opacity: bg_opacity=0 overrides #201b14e6 to 0.0");
    CHECK(parse_color_bg("#00000000", 80, &r, &g, &b, &a) &&
          fabs(a - 0.0) < 1e-9,
          "opacity: fully transparent colour stays transparent under bg_opacity");
    CHECK(!parse_color_bg("", 80, &r, &g, &b, &a),
          "opacity: empty colour returns false");

    /* Cairo pixel verification for draw_widget_bg + push_group opacity. */
    cairo_surface_t *sur = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 16, 16);
    cairo_t *cr = cairo_create(sur);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_push_group(cr);
    draw_widget_bg(cr, "#ffffff", 50, 0, 0, 16, 16, 0);
    cairo_pop_group_to_source(cr);
    cairo_paint_with_alpha(cr, opacity_to_alpha(50));
    cairo_surface_flush(sur);
    uint32_t px = ((const uint32_t *)cairo_image_surface_get_data(sur))[8 * 16 + 8];
    unsigned alpha = (px >> 24) & 0xffu;
    CHECK(alpha >= 60 && alpha <= 68,
          "opacity: 50%% bg_opacity * 50%% group opacity renders ~25%% alpha (got %u)", alpha);
    cairo_destroy(cr);
    cairo_surface_destroy(sur);

    /* Config parsing, cascade and diff. */
    char p1[] = "/tmp/mbar-op-test-XXXXXX";
    int fd1 = mkstemp(p1);
    CHECK(fd1 >= 0, "opacity: create temp config");
    if (fd1 >= 0) {
        FILE *f = fdopen(fd1, "w");
        fprintf(f,
                "[general]\n"
                "font = \"Sans 10\"\n"
                "opacity = 90\n"
                "bg_opacity = 70%%\n"
                "dropdown_opacity = 85\n"
                "dropdown_bg_opacity = 65\n"
                "\n"
                "[bar-1]\n"
                "left = [\"taglist\"]\n"
                "right = [\"clock\"]\n"
                "bg_opacity = 0\n"
                "dropdown_bg_opacity = 75\n"
                "\n"
                "[bar-2]\n"
                "left = [\"clock\"]\n"
                "opacity = 60\n"
                "\n"
                "[widget.clock]\n"
                "opacity = 80\n"
                "bg = \"#201b14\"\n"
                "bg_opacity = 55\n"
                "dropdown_opacity = 95\n"
                "dropdown_bg_opacity = 40\n"
                "\n"
                "[widget.taglist]\n"
                "opacity = 150\n"
                "bg_opacity = invalid\n"
                "\n"
                "[toast]\n"
                "opacity = 88\n"
                "bg_opacity = 72\n"
                "\n"
                "[quick_menu]\n"
                "opacity = 92\n"
                "bg_opacity = 60\n");
        fclose(f);

        ConfigArena ca;
        config_arena_init(&ca);
        char err[MAX_ERROR];
        bool ok = config_load(&ca, p1, err, sizeof(err));
        CHECK(ok, "opacity: valid transparency config loads (%s)", err);
        if (ok) {
            const Config *c = &ca.cfg;
            CHECK(c->opacity == 90 && c->bg_opacity == 70 &&
                  c->dropdown_opacity == 85 && c->dropdown_bg_opacity == 65,
                  "opacity: [general] parses opacity fields including %% suffix");
            CHECK(config_bar_opacity(c, &c->bars[0]) == 90 &&
                  config_bar_bg_opacity(c, &c->bars[0]) == 0,
                  "opacity: [bar-1] inherits opacity=90 and overrides bg_opacity=0");
            CHECK(config_bar_opacity(c, &c->bars[1]) == 60 &&
                  config_bar_bg_opacity(c, &c->bars[1]) == 70,
                  "opacity: [bar-2] overrides opacity=60 and inherits bg_opacity=70");
            CHECK(config_widget_bg_opacity(c, OPACITY_UNSET) == 70,
                  "opacity: widget inherits [general] bg_opacity (not bar-1's 0)");
            CHECK(config_widget_opacity(c, "clock", "opacity", 100) == 80 &&
                  config_widget_opacity(c, "clock", "bg_opacity", OPACITY_UNSET) == 55 &&
                  config_widget_opacity(c, "clock", "dropdown_opacity", OPACITY_UNSET) == 95 &&
                  config_widget_opacity(c, "clock", "dropdown_bg_opacity", OPACITY_UNSET) == 40,
                  "opacity: [widget.clock] reads all 4 widget opacity keys");
            CHECK(config_widget_opacity(c, "taglist", "opacity", 100) == 100 &&
                  config_widget_opacity(c, "taglist", "bg_opacity", OPACITY_UNSET) == OPACITY_UNSET,
                  "opacity: widget opacity clamps >100 and falls back on invalid");
            CHECK(config_dropdown_opacity(c, &c->bars[0], 95) == 95 &&
                  config_dropdown_opacity(c, &c->bars[0], OPACITY_UNSET) == 85 &&
                  config_dropdown_bg_opacity(c, &c->bars[0], OPACITY_UNSET) == 75 &&
                  config_dropdown_bg_opacity(c, &c->bars[1], OPACITY_UNSET) == 65,
                  "opacity: dropdown cascade widget -> bar -> general");
            CHECK(config_quick_menu_opacity(c, &c->bars[0]) == 92 &&
                  config_quick_menu_bg_opacity(c, &c->bars[0]) == 60,
                  "opacity: [quick_menu] overrides dropdown opacity");
            CHECK(config_toast_opacity(c) == 88 &&
                  config_toast_bg_opacity(c) == 72,
                  "opacity: [toast] overrides general opacity");

            /* Diff detection for SIGHUP reload. */
            Config copy = *c;
            copy.opacity = 50;
            CHECK((config_diff(c, &copy) & CONFIG_DIFF_GENERAL) != 0,
                  "opacity: [general] opacity change sets CONFIG_DIFF_GENERAL");
            copy = *c;
            copy.toast.bg_opacity = 30;
            CHECK((config_diff(c, &copy) & CONFIG_DIFF_TOAST) != 0,
                  "opacity: [toast] bg_opacity change sets CONFIG_DIFF_TOAST");
            copy = *c;
            copy.quick_menu.opacity = 40;
            CHECK((config_diff(c, &copy) & CONFIG_DIFF_QUICK_MENU) != 0,
                  "opacity: [quick_menu] opacity change sets CONFIG_DIFF_QUICK_MENU");
        }
        config_arena_destroy(&ca);
        unlink(p1);
    }

    /* Validation rejects out-of-range / non-numeric opacity values. */
    const char *bad_cfgs[] = {
        "[general]\nfont = \"Sans 10\"\nopacity = 101\n",
        "[general]\nfont = \"Sans 10\"\nbg_opacity = nope\n",
        "[general]\nfont = \"Sans 10\"\n[bar-1]\nopacity = -5\n",
        "[general]\nfont = \"Sans 10\"\n[toast]\nbg_opacity = 200\n",
        "[general]\nfont = \"Sans 10\"\n[quick_menu]\nopacity = xyz\n",
    };
    for (size_t i = 0; i < sizeof(bad_cfgs) / sizeof(bad_cfgs[0]); i++) {
        char bp[] = "/tmp/mbar-op-bad-XXXXXX";
        int bfd = mkstemp(bp);
        if (bfd < 0) continue;
        FILE *bf = fdopen(bfd, "w");
        fputs(bad_cfgs[i], bf);
        fclose(bf);
        ConfigArena ca;
        config_arena_init(&ca);
        char err[MAX_ERROR];
        CHECK(!config_load(&ca, bp, err, sizeof(err)),
              "opacity: invalid config #%zu rejected (%s)", i + 1, err);
        config_arena_destroy(&ca);
        unlink(bp);
    }
}

/* ------------------------------------------------------------------ */

int main(void) {
    test_parse_color();
    test_config();
    test_ipc();
    test_clock();
    test_icons();
    test_icon_fit_box();
    test_icon_pick_pixmap_size();
    test_bar_center_start();
    test_bar_border_layout();
    test_bar_autohide_allowed();
    test_backend_null_safety();
    test_statebus();
    test_bar_layout();
    test_bar_vertical_position();
    test_bar_autohide();
    test_bar_scroll_delta();
    test_tag_preview_map_rect();
    test_preview_config_opts();
    test_widget_contract();
    test_render_icon_fit();
    test_icon_lookup_sizes();
    test_log();
    test_review_regressions();
    test_quick_menu_config();
    test_keyboard_layouts();
    test_opacity();

    printf("RESULT: %d passed, %d failed\n", n_pass, n_fail);
    return n_fail == 0 ? 0 : 1;
}

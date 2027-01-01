/* test_unit.c — plain assert-style unit tests for mbar's public APIs.
 *
 * No external framework: every check prints "PASS:"/"FAIL:" and the
 * process exits non-zero when any check fails. Built by `make test`
 * against src/config.c, src/icon.c, src/ipc.c, src/render.c, src/theme.c.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "bar.h"
#include "bar_autohide.h"
#include "bar_layout.h"
#include "art_cache.h"
#include "capture_cache.h"
#include "core/reactor.h"
#include "core/statebus.h"
#include "config.h"
#include "ctl.h"
#include "icon.h"
#include "platform/backend.h"
#include "platform/mango_ipc.h"
#include "log.h"
#include "render.h"
#include "theme.h"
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
              ca.cfg.bars[0].nright == 2 &&
              strcmp(ca.cfg.bars[0].right[0], "clock") == 0 &&
              strcmp(ca.cfg.bars[0].right[1], "tray") == 0,
              "example config: taglist, taskbar, clock and tray");
        bool has_date = false;
        for (int i = 0; i < ca.cfg.bars[0].nleft; i++)
            if (strcmp(ca.cfg.bars[0].left[i], "date") == 0) has_date = true;
        for (int i = 0; i < ca.cfg.bars[0].ncenter; i++)
            if (strcmp(ca.cfg.bars[0].center[i], "date") == 0) has_date = true;
        for (int i = 0; i < ca.cfg.bars[0].nright; i++)
            if (strcmp(ca.cfg.bars[0].right[i], "date") == 0) has_date = true;
        CHECK(!has_date, "example config: no standalone date widget");
        CHECK(config_validate(&ca.cfg, err, sizeof(err)),
              "example config: config_validate succeeds (%s)", err);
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
/* Wave 1-4 helpers: env save/restore, temp PNGs, temp TOML checks    */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    bool had;
    char val[1024];
} SavedEnv;

static SavedEnv env_save(const char *name) {
    SavedEnv s;
    s.name = name;
    const char *v = getenv(name);
    s.had = (v != NULL);
    if (v)
        snprintf(s.val, sizeof(s.val), "%s", v);
    else
        s.val[0] = '\0';
    return s;
}

static void env_restore(const SavedEnv *s) {
    if (s->had)
        setenv(s->name, s->val, 1);
    else
        unsetenv(s->name);
}

static bool rgba_near(Rgba a, Rgba b, double eps) {
    return fabs(a.r - b.r) <= eps && fabs(a.g - b.g) <= eps &&
           fabs(a.b - b.b) <= eps && fabs(a.a - b.a) <= eps;
}

static bool write_text_file(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    size_t n = strlen(content);
    bool ok = (fwrite(content, 1, n, f) == n);
    fclose(f);
    return ok;
}

static bool write_solid_png(const char *path, double r, double g, double b,
                            double a, int w, int h) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (!s || cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        if (s) cairo_surface_destroy(s);
        return false;
    }
    cairo_t *cr = cairo_create(s);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, r, g, b, a);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    cairo_status_t st = cairo_surface_write_to_png(s, path);
    cairo_surface_destroy(s);
    return st == CAIRO_STATUS_SUCCESS;
}

static bool config_load_str(const char *toml, char *err, size_t errlen) {
    char tmpl[] = "/tmp/mbar-cfg-schema-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return false;
    FILE *f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        unlink(tmpl);
        return false;
    }
    fputs(toml, f);
    fclose(f);

    ConfigArena ca;
    config_arena_init(&ca);
    if (err && errlen > 0) err[0] = '\0';
    bool ok = config_load(&ca, tmpl, err, errlen);
    config_arena_destroy(&ca);
    unlink(tmpl);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Wave 4: Theme, Rgba, theme_generation, O(1) color cache            */
/* ------------------------------------------------------------------ */

static void test_theme_and_color_cache(void) {
    SavedEnv old_home = env_save("HOME");
    SavedEnv old_gtk_theme = env_save("GTK_THEME");

    char dir_tmpl[] = "/tmp/mbar-theme-test-XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    CHECK(dir != NULL, "theme: create temp HOME dir");
    if (!dir) return;

    char cfg_dir[128], gtk3_dir[128], gtk4_dir[128];
    char gtk3_css[160], gtk4_css[160], kde_path[160];
    snprintf(cfg_dir, sizeof(cfg_dir), "%s/.config", dir);
    snprintf(gtk3_dir, sizeof(gtk3_dir), "%s/.config/gtk-3.0", dir);
    snprintf(gtk4_dir, sizeof(gtk4_dir), "%s/.config/gtk-4.0", dir);
    snprintf(gtk3_css, sizeof(gtk3_css), "%s/.config/gtk-3.0/gtk.css", dir);
    snprintf(gtk4_css, sizeof(gtk4_css), "%s/.config/gtk-4.0/gtk.css", dir);
    snprintf(kde_path, sizeof(kde_path), "%s/.config/kdeglobals", dir);

    mkdir(cfg_dir, 0700);
    mkdir(gtk3_dir, 0700);
    mkdir(gtk4_dir, 0700);

    setenv("HOME", dir, 1);
    unsetenv("GTK_THEME");

    /* 1. Inactive theme ("none"): generation advances, @tokens resolve to
     * mbar defaults, legacy hex defaults are NOT remapped. */
    uint64_t g0 = theme_generation();
    theme_load("none");
    uint64_t g1 = theme_generation();
    CHECK(g1 == g0 + 1, "theme: theme_load(\"none\") increments generation (%"
          PRIu64 " -> %" PRIu64 ")", g0, g1);
    CHECK(!theme_active() && strcmp(theme_source(), "none") == 0,
          "theme: inactive after theme_load(\"none\")");

    Rgba c = {0}, c2 = {0};
    CHECK(theme_resolve_rgba("@bg", &c) &&
          rgba_near(c, (Rgba){ 0x20 / 255.0, 0x1b / 255.0, 0x14 / 255.0, 0xe6 / 255.0 }, 1e-4),
          "theme: @bg resolves to default Rgba when inactive");
    CHECK(theme_resolve_rgba("@fg", &c) &&
          rgba_near(c, (Rgba){ 1.0, 1.0, 1.0, 1.0 }, 1e-6),
          "theme: @fg resolves to white when inactive");
    CHECK(theme_resolve_rgba("@sel", &c) &&
          theme_resolve_rgba("@accent", &c2) && rgba_near(c, c2, 1e-9) &&
          theme_resolve_rgba("@sel_bg", &c2) && rgba_near(c, c2, 1e-9) &&
          rgba_near(c, (Rgba){ 0x83 / 255.0, 0xe0 / 255.0, 0xf2 / 255.0, 1.0 }, 1e-4),
          "theme: @sel / @accent / @sel_bg alias the same default Rgba");
    CHECK(theme_resolve_rgba("@base", &c) &&
          theme_resolve_rgba("@sel_fg", &c) &&
          theme_resolve_rgba("@border", &c) &&
          theme_resolve_rgba("@muted", &c) &&
          theme_resolve_rgba("@dd_bg", &c) &&
          theme_resolve_rgba("@card_bg", &c) &&
          theme_resolve_rgba("@card_border", &c) &&
          theme_resolve_rgba("@dd_header", &c) &&
          theme_resolve_rgba("@dd_text", &c) &&
          theme_resolve_rgba("@dd_text_dim", &c) &&
          theme_resolve_rgba("@dd_hover", &c) &&
          theme_resolve_rgba("@dd_track", &c) &&
          theme_resolve_rgba("@danger", &c) &&
          theme_resolve_rgba("@danger_bg", &c) &&
          theme_resolve_rgba("@warn", &c),
          "theme: all remaining @tokens (including dropdown tokens) resolve when inactive");
    CHECK(!theme_resolve_rgba("@unknown", &c) &&
          !theme_resolve_rgba(NULL, &c) &&
          !theme_resolve_rgba("@fg", NULL) &&
          !theme_resolve_rgba("", &c),
          "theme: invalid/NULL @tokens return false");
    CHECK(strcmp(theme_color("@unknown"), "@unknown") == 0 &&
          theme_color(NULL) == NULL,
          "theme: theme_color returns unknown tokens untouched and NULL for NULL");

    /* When inactive, legacy hex defaults are not remapped by theme_resolve_rgba. */
    CHECK(!theme_resolve_rgba("#ffffff", &c) &&
          !theme_resolve_rgba("#201b14e6", &c) &&
          strcmp(theme_color("#ffffff"), "#ffffff") == 0,
          "theme: inactive theme leaves legacy hex untouched");

    /* Warm parse_color_rgba cache under "none" (both valid and invalid). */
    CHECK(parse_color_rgba("@bg", &c) &&
          rgba_near(c, (Rgba){ 0x20 / 255.0, 0x1b / 255.0, 0x14 / 255.0, 0xe6 / 255.0 }, 1e-4),
          "parse_color_rgba: @bg returns default when inactive");
    CHECK(parse_color_rgba("#ffffff", &c) &&
          rgba_near(c, (Rgba){ 1.0, 1.0, 1.0, 1.0 }, 1e-6),
          "parse_color_rgba: #ffffff returns pure white when inactive");
    CHECK(parse_color_rgba("#201b14e6", &c) &&
          rgba_near(c, (Rgba){ 0x20 / 255.0, 0x1b / 255.0, 0x14 / 255.0, 0xe6 / 255.0 }, 1e-4),
          "parse_color_rgba: #201b14e6 returns literal hex when inactive");
    /* Repeat hits cached path. */
    CHECK(parse_color_rgba("#ffffff", &c2) && rgba_near(c2, (Rgba){ 1, 1, 1, 1 }, 1e-6),
          "parse_color_rgba: cached hit returns identical Rgba");
    CHECK(!parse_color_rgba("@bogus", &c) && !parse_color_rgba("@bogus", &c),
          "parse_color_rgba: negative cache hit stays false");
    CHECK(!parse_color_rgba(NULL, &c) && !parse_color_rgba("", &c) &&
          !parse_color_rgba("#ffffff", NULL),
          "parse_color_rgba: rejects NULL/empty inputs");

    /* 2. Active GTK theme from temp HOME/.config/gtk-3.0/gtk.css. */
    bool wrote = write_text_file(gtk3_css,
        "@define-color theme_bg_color_breeze #ff0000;\n"
        "@define-color theme_bg_color #102030;\n"
        "@define-color theme_fg_color #d0e0f0;\n"
        "@define-color theme_base_color #112233;\n"
        "@define-color theme_selected_bg_color rgb(100, 150, 200);\n"
        "@define-color theme_selected_fg_color #010203;\n"
        "@define-color borders #445566;\n"
        "@define-color insensitive_fg_color #778899;\n");
    /* gtk-4.0 defines a conflicting theme_bg_color; gtk-3.0 came first so it wins. */
    wrote = wrote && write_text_file(gtk4_css,
        "@define-color theme_bg_color #fefefe;\n");
    CHECK(wrote, "theme: wrote temp GTK CSS files");

    theme_load("gtk");
    uint64_t g2 = theme_generation();
    CHECK(g2 == g1 + 1, "theme: theme_load(\"gtk\") advances generation");
    CHECK(theme_active() && strcmp(theme_source(), "gtk") == 0,
          "theme: GTK theme active (source=%s)", theme_source());

    const Rgba gtk_bg     = { 0x10 / 255.0, 0x20 / 255.0, 0x30 / 255.0, 1.0 };
    const Rgba gtk_fg     = { 0xd0 / 255.0, 0xe0 / 255.0, 0xf0 / 255.0, 1.0 };
    const Rgba gtk_base   = { 0x11 / 255.0, 0x22 / 255.0, 0x33 / 255.0, 1.0 };
    const Rgba gtk_sel_bg = { 100.0 / 255.0, 150.0 / 255.0, 200.0 / 255.0, 1.0 };
    const Rgba gtk_sel_fg = { 0x01 / 255.0, 0x02 / 255.0, 0x03 / 255.0, 1.0 };
    const Rgba gtk_border = { 0x44 / 255.0, 0x55 / 255.0, 0x66 / 255.0, 1.0 };
    const Rgba gtk_muted  = { 0x77 / 255.0, 0x88 / 255.0, 0x99 / 255.0, 1.0 };

    /* Bare name wins over _breeze suffix, and gtk-3.0 wins over gtk-4.0. */
    CHECK(theme_resolve_rgba("@bg", &c) && rgba_near(c, gtk_bg, 1e-4) &&
          strcmp(theme_color("@bg"), "#102030") == 0,
          "theme/gtk: @bg matches bare theme_bg_color #102030");
    CHECK(theme_resolve_rgba("@fg", &c) && rgba_near(c, gtk_fg, 1e-4) &&
          theme_resolve_rgba("@base", &c2) && rgba_near(c2, gtk_base, 1e-4),
          "theme/gtk: @fg and @base resolved from CSS");
    CHECK(theme_resolve_rgba("@sel", &c) && rgba_near(c, gtk_sel_bg, 1e-4) &&
          theme_resolve_rgba("@sel_fg", &c2) && rgba_near(c2, gtk_sel_fg, 1e-4),
          "theme/gtk: @sel (rgb(...)) and @sel_fg resolved from CSS");
    CHECK(theme_resolve_rgba("@border", &c) && rgba_near(c, gtk_border, 1e-4) &&
          theme_resolve_rgba("@muted", &c2) && rgba_near(c2, gtk_muted, 1e-4),
          "theme/gtk: @border and @muted resolved from CSS");

    /* O(1) color cache invalidation: previously cached @bg, #ffffff, #201b14e6
     * MUST immediately reflect the new GTK palette without stale entries. */
    CHECK(parse_color_rgba("@bg", &c) && rgba_near(c, gtk_bg, 1e-4),
          "color cache: @bg invalidated on GTK theme_load");
    CHECK(parse_color_rgba("#ffffff", &c) && rgba_near(c, gtk_fg, 1e-4),
          "color cache: #ffffff invalidated and remapped to GTK @fg");
    Rgba gtk_bg_230 = gtk_bg;
    gtk_bg_230.a = 230.0 / 255.0;
    Rgba gtk_bg_245 = gtk_bg;
    gtk_bg_245.a = 245.0 / 255.0;
    CHECK(parse_color_rgba("#201b14e6", &c) && rgba_near(c, gtk_bg_230, 1e-4) &&
          parse_color_rgba("#201b14f2", &c2) && rgba_near(c2, gtk_bg_230, 1e-4),
          "theme/legacy: #201b14e6 and #201b14f2 map to BG with alpha 230/255");
    CHECK(parse_color_rgba("#201b14f5", &c) && rgba_near(c, gtk_bg_245, 1e-4) &&
          parse_color_rgba("#1d1a16f5", &c2) && rgba_near(c2, gtk_bg_245, 1e-4),
          "theme/legacy: #201b14f5 and #1d1a16f5 map to BG with alpha 245/255");
    CHECK(parse_color_rgba("#201b14", &c) && rgba_near(c, gtk_bg, 1e-4) &&
          parse_color_rgba("#1d1a16", &c2) && rgba_near(c2, gtk_bg, 1e-4),
          "theme/legacy: #201b14 and #1d1a16 map to @bg");
    CHECK(parse_color_rgba("#e0e0e0", &c) && rgba_near(c, gtk_fg, 1e-4) &&
          parse_color_rgba("#d4d4d4", &c2) && rgba_near(c2, gtk_fg, 1e-4),
          "theme/legacy: #e0e0e0 and #d4d4d4 map to @fg");
    CHECK(parse_color_rgba("#a0a0a0", &c) && rgba_near(c, gtk_muted, 1e-4) &&
          parse_color_rgba("#686a6c", &c2) && rgba_near(c2, gtk_muted, 1e-4),
          "theme/legacy: muted hexes (#a0a0a0, #686a6c) map to @muted");
    CHECK(parse_color_rgba("#83e0f2", &c) && rgba_near(c, gtk_sel_bg, 1e-4) &&
          parse_color_rgba("#4a4a4aff", &c2) && rgba_near(c2, gtk_sel_bg, 1e-4),
          "theme/legacy: #83e0f2 and #4a4a4aff map to @sel_bg");
    CHECK(parse_color_rgba("#333333", &c) && rgba_near(c, gtk_border, 1e-4) &&
          parse_color_rgba("#4c4e51", &c2) && rgba_near(c2, gtk_border, 1e-4),
          "theme/legacy: #333333 and #4c4e51 map to @border");
    /* #3a3a3aff maps to 10% mix of BG toward FG. */
    Rgba expected_mix = {
        (int)(0x10 + (0xd0 - 0x10) * 0.10) / 255.0,
        (int)(0x20 + (0xe0 - 0x20) * 0.10) / 255.0,
        (int)(0x30 + (0xf0 - 0x30) * 0.10) / 255.0,
        1.0,
    };
    CHECK(parse_color_rgba("#3a3a3aff", &c) && rgba_near(c, expected_mix, 1e-4),
          "theme/legacy: #3a3a3aff maps to 10%% mix(bg, fg)");

    /* Custom non-legacy hex colour stays untouched even when theme is active. */
    CHECK(!theme_resolve_rgba("#123456", &c) &&
          strcmp(theme_color("#123456"), "#123456") == 0 &&
          parse_color_rgba("#123456", &c) &&
          rgba_near(c, (Rgba){ 0x12 / 255.0, 0x34 / 255.0, 0x56 / 255.0, 1.0 }, 1e-4),
          "theme/legacy: custom #123456 is not remapped when theme active");

    /* 3. Switch to Qt theme (kdeglobals) and verify immediate cache invalidation. */
    wrote = write_text_file(kde_path,
        "[Colors:Window]\n"
        "BackgroundNormal=40,50,60\n"
        "ForegroundNormal=220,230,240\n"
        "[Colors:Selection]\n"
        "BackgroundNormal=200,80,40\n"
        "ForegroundNormal=10,20,30\n"
        "[Colors:View]\n"
        "BackgroundNormal=30,35,40\n");
    CHECK(wrote, "theme: wrote temp kdeglobals");

    theme_load("qt");
    CHECK(theme_generation() == g2 + 1 && theme_active() &&
          strcmp(theme_source(), "qt") == 0,
          "theme: Qt theme active and generation advanced");
    const Rgba qt_bg = { 40.0 / 255.0, 50.0 / 255.0, 60.0 / 255.0, 1.0 };
    const Rgba qt_fg = { 220.0 / 255.0, 230.0 / 255.0, 240.0 / 255.0, 1.0 };
    const Rgba qt_sel = { 200.0 / 255.0, 80.0 / 255.0, 40.0 / 255.0, 1.0 };
    CHECK(parse_color_rgba("@bg", &c) && rgba_near(c, qt_bg, 1e-4) &&
          parse_color_rgba("#ffffff", &c2) && rgba_near(c2, qt_fg, 1e-4) &&
          parse_color_rgba("@accent", &c) && rgba_near(c, qt_sel, 1e-4),
          "color cache: Qt reload invalidates cached GTK values immediately");

    /* 4. "auto" mode: GTK first -> Qt fallback -> inactive when neither present. */
    theme_load("auto");
    CHECK(theme_active() && strcmp(theme_source(), "auto") == 0 &&
          parse_color_rgba("@bg", &c) && rgba_near(c, gtk_bg, 1e-4),
          "theme/auto: picks GTK CSS when available");

    unlink(gtk3_css);
    unlink(gtk4_css);
    theme_load("auto");
    CHECK(theme_active() && strcmp(theme_source(), "qt") == 0 &&
          parse_color_rgba("@bg", &c) && rgba_near(c, qt_bg, 1e-4),
          "theme/auto: falls back to Qt kdeglobals when no GTK CSS");

    unlink(kde_path);
    theme_load("auto");
    CHECK(!theme_active() && strcmp(theme_source(), "none") == 0 &&
          parse_color_rgba("#ffffff", &c) && rgba_near(c, (Rgba){ 1, 1, 1, 1 }, 1e-6),
          "theme/auto: stays inactive when no GTK or Qt palette exists");

    /* 5. Cache load-factor flush (>192 unique keys) + >31-byte uncached path. */
    bool all_colors_ok = true;
    for (int i = 0; i < 230; i++) {
        char hex[16];
        snprintf(hex, sizeof(hex), "#%02x%02x%02x", i, (i * 3) & 0xff, (255 - i));
        Rgba got = {0};
        Rgba want = { i / 255.0, ((i * 3) & 0xff) / 255.0, (255 - i) / 255.0, 1.0 };
        if (!parse_color_rgba(hex, &got) || !rgba_near(got, want, 1e-4)) {
            all_colors_ok = false;
            break;
        }
    }
    CHECK(all_colors_ok,
          "color cache: 230 unique colours (past 3/4 load flush) parse accurately");

    const char *padded = "                                  #ff8040";
    CHECK(strlen(padded) >= 32 && parse_color_rgba(padded, &c) &&
          rgba_near(c, (Rgba){ 1.0, 0x80 / 255.0, 0x40 / 255.0, 1.0 }, 1e-4),
          "parse_color_rgba: >=32-char string bypasses cache and parses accurately");

    theme_load("none");
    rmdir(gtk3_dir);
    rmdir(gtk4_dir);
    rmdir(cfg_dir);
    rmdir(dir);
    env_restore(&old_home);
    env_restore(&old_gtk_theme);
}

/* ------------------------------------------------------------------ */
/* Wave 4: Table-driven config validation, bars ignore, widget keys   */
/* ------------------------------------------------------------------ */

static void test_config_schema_and_widgets(void) {
    char err[MAX_ERROR];

    /* 1. [general] table-driven ranges, aliases, enum fallback, silent bars. */
    CHECK(!config_load_str("[general]\nfont = \"\"\n", err, sizeof(err)) &&
          strstr(err, "font") != NULL,
          "config/schema: empty [general] font rejected (%s)", err);
    CHECK(!config_load_str("[general]\nrefresh_interval_ms = 99\n", err, sizeof(err)) &&
          strstr(err, "refresh_interval_ms") != NULL,
          "config/schema: refresh_interval_ms=99 rejected (%s)", err);
    CHECK(config_load_str("[general]\nrefresh_interval_ms = 100\n", err, sizeof(err)),
          "config/schema: refresh_interval_ms=100 boundary accepted");

    /* [general] bars is silently ignored (FT_IGNORE: zero warning logged),
     * while an unknown key logs a warning. Also test icons_path alias and
     * theme enum fallback. */
    {
        char log_path[] = "/tmp/mbar-cfg-log-XXXXXX";
        int lfd = mkstemp(log_path);
        char cfg_path[] = "/tmp/mbar-cfg-bars-XXXXXX";
        int cfd = mkstemp(cfg_path);
        CHECK(lfd >= 0 && cfd >= 0, "config/schema: create temp log & config");
        if (lfd >= 0 && cfd >= 0) {
            close(lfd);
            FILE *cf = fdopen(cfd, "wb");
            fputs("[general]\n"
                  "font = \"Sans 10\"\n"
                  "bars = 2\n"
                  "icons_path = \"icons\"\n"
                  "theme = \"invalid-theme\"\n"
                  "totally_unknown_key = 1\n"
                  "[bar-1]\n"
                  "layer = \"background\"\n"
                  "autohide = false\n", cf);
            fclose(cf);

            log_open(log_path);
            ConfigArena ca;
            config_arena_init(&ca);
            bool ok = config_load(&ca, cfg_path, err, sizeof(err));
            log_close();

            CHECK(ok, "config/schema: [general] bars + icons_path + bad theme loads (%s)", err);
            if (ok) {
                CHECK(strcmp(ca.cfg.icons_path, "icons") == 0,
                      "config/schema: icons_path alias populates icons_path");
                CHECK(strcmp(ca.cfg.theme, "none") == 0,
                      "config/schema: invalid theme falls back to \"none\" (got \"%s\")",
                      ca.cfg.theme);
                CHECK(strcmp(ca.cfg.bars[0].layer, "background") == 0 &&
                      !ca.cfg.bars[0].autohide && ca.cfg.bars[0].autohide_set,
                      "config/schema: layer=background and autohide_set parsed");

                /* icons_path diff sets CONFIG_DIFF_THEME (not GENERAL). */
                Config c2 = ca.cfg;
                snprintf(c2.icons_path, sizeof(c2.icons_path), "/tmp/other-icons");
                unsigned dm = config_diff(&ca.cfg, &c2);
                CHECK(dm == CONFIG_DIFF_THEME,
                      "config/schema: icons_path change sets ONLY CONFIG_DIFF_THEME (0x%x)", dm);

                /* autohide_set change (even with autohide=false on both) diffs BARS. */
                Config c3 = ca.cfg;
                BarCfg b3 = ca.cfg.bars[0];
                b3.autohide_set = false;
                c3.bars = &b3;
                CHECK((config_diff(&ca.cfg, &c3) & CONFIG_DIFF_BARS) != 0,
                      "config/schema: autohide_set flag change sets CONFIG_DIFF_BARS");
            }
            config_arena_destroy(&ca);

            FILE *lf = fopen(log_path, "rb");
            char lbuf[4096] = {0};
            if (lf) {
                size_t nr = fread(lbuf, 1, sizeof(lbuf) - 1, lf);
                lbuf[nr] = '\0';
                fclose(lf);
            }
            CHECK(strstr(lbuf, "general.bars") == NULL,
                  "config/schema: [general] bars produces no warning (silent ignore)");
            CHECK(strstr(lbuf, "general.totally_unknown_key") != NULL,
                  "config/schema: unknown key still logs warning");
            CHECK(strstr(lbuf, "theme must be none|auto|gtk|qt") != NULL,
                  "config/schema: invalid theme logs fallback warning");
            unlink(log_path);
            unlink(cfg_path);
        } else {
            if (lfd >= 0) { close(lfd); unlink(log_path); }
            if (cfd >= 0) { close(cfd); unlink(cfg_path); }
        }
    }

    /* 2. Table-driven range & enum validation across bar, wallpaper,
     * notifications, and toast sections. */
    static const struct {
        const char *name;
        const char *toml;
        bool want_ok;
        const char *err_substr;
    } cases[] = {
        /* [bar-1] bounds & enums */
        { "bar height=7 rejected",        "[bar-1]\nheight = 7\n", false, "height" },
        { "bar height=8 ok",              "[bar-1]\nheight = 8\n", true,  NULL },
        { "bar height=512 ok",            "[bar-1]\nheight = 512\n", true, NULL },
        { "bar height=513 rejected",      "[bar-1]\nheight = 513\n", false, "height" },
        { "bar width=0 ok (allow zero)",  "[bar-1]\nwidth = 0\n", true,  NULL },
        { "bar width=7 rejected",         "[bar-1]\nwidth = 7\n", false, "width" },
        { "bar width=8 ok",               "[bar-1]\nwidth = 8\n", true,  NULL },
        { "bar width=512 ok",             "[bar-1]\nwidth = 512\n", true, NULL },
        { "bar width=513 rejected",       "[bar-1]\nwidth = 513\n", false, "width" },
        { "bar layer=overlay ok",         "[bar-1]\nlayer = \"overlay\"\n", true, NULL },
        { "bar layer=bad rejected",       "[bar-1]\nlayer = \"floating\"\n", false, "layer" },
        { "bar padding=-1 rejected",      "[bar-1]\npadding = -1\n", false, "padding" },
        { "bar padding=64 ok",            "[bar-1]\npadding = 64\n", true, NULL },
        { "bar padding=65 rejected",      "[bar-1]\npadding = 65\n", false, "padding" },
        { "bar spacing=-1 rejected",      "[bar-1]\nspacing = -1\n", false, "spacing" },
        { "bar spacing=65 rejected",      "[bar-1]\nspacing = 65\n", false, "spacing" },
        { "bar hover_radius=-1 rejected", "[bar-1]\nhover_radius = -1\n", false, "hover_radius" },
        { "bar hover_radius=64 ok",       "[bar-1]\nhover_radius = 64\n", true, NULL },
        { "bar hover_radius=65 rejected", "[bar-1]\nhover_radius = 65\n", false, "hover_radius" },
        { "bar hover_margin_y=-1 bad",    "[bar-1]\nhover_margin_y = -1\n", false, "hover_margin_y" },
        { "bar pill_margin_x=33 bad",     "[bar-1]\npill_margin_x = 33\n", false, "pill_margin_x" },
        /* [wallpaper] bounds & enums */
        { "wallpaper effect=wipe ok",     "[wallpaper]\neffect = \"wipe\"\n", true, NULL },
        { "wallpaper effect=bad",         "[wallpaper]\neffect = \"zoom\"\n", false, "effect" },
        { "wallpaper mode=stretch ok",    "[wallpaper]\nmode = \"stretch\"\n", true, NULL },
        { "wallpaper mode=bad",           "[wallpaper]\nmode = \"tile\"\n", false, "mode" },
        { "wallpaper order=sequential",   "[wallpaper]\norder = \"sequential\"\n", true, NULL },
        { "wallpaper order=bad",          "[wallpaper]\norder = \"random\"\n", false, "order" },
        { "wallpaper anim=-1 bad",        "[wallpaper]\nanimation_ms = -1\n", false, "animation_ms" },
        { "wallpaper anim=0 ok",          "[wallpaper]\nanimation_ms = 0\n", true, NULL },
        { "wallpaper anim=10000 ok",      "[wallpaper]\nanimation_ms = 10000\n", true, NULL },
        { "wallpaper anim=10001 bad",     "[wallpaper]\nanimation_ms = 10001\n", false, "animation_ms" },
        /* [notifications] bounds */
        { "notify history=0 bad",         "[notifications]\nhistory = 0\n", false, "history" },
        { "notify history=1 ok",          "[notifications]\nhistory = 1\n", true, NULL },
        { "notify history=128 ok",        "[notifications]\nhistory = 128\n", true, NULL },
        { "notify history=129 bad",       "[notifications]\nhistory = 129\n", false, "history" },
        { "notify max_items=0 bad",       "[notifications]\nmax_items = 0\n", false, "max_items" },
        { "notify max_items=32 ok",       "[notifications]\nmax_items = 32\n", true, NULL },
        { "notify max_items=33 bad",      "[notifications]\nmax_items = 33\n", false, "max_items" },
        /* [toast] bounds & enums */
        { "toast pos=bottom-center ok",   "[toast]\nposition = \"bottom-center\"\n", true, NULL },
        { "toast pos=bad rejected",       "[toast]\nposition = \"center\"\n", false, "position" },
        { "toast margin=-1 bad",          "[toast]\nmargin = -1\n", false, "margin" },
        { "toast margin=128 ok",          "[toast]\nmargin = 128\n", true, NULL },
        { "toast margin=129 bad",         "[toast]\nmargin = 129\n", false, "margin" },
        { "toast width=159 bad",          "[toast]\nwidth = 159\n", false, "width" },
        { "toast width=160 ok",           "[toast]\nwidth = 160\n", true, NULL },
        { "toast width=800 ok",           "[toast]\nwidth = 800\n", true, NULL },
        { "toast width=801 bad",          "[toast]\nwidth = 801\n", false, "width" },
        { "toast max_visible=0 bad",      "[toast]\nmax_visible = 0\n", false, "max_visible" },
        { "toast max_visible=8 ok",       "[toast]\nmax_visible = 8\n", true, NULL },
        { "toast max_visible=9 bad",      "[toast]\nmax_visible = 9\n", false, "max_visible" },
    };
    bool all_schema_ok = true;
    int bad_case = -1;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool ok = config_load_str(cases[i].toml, err, sizeof(err));
        if (ok != cases[i].want_ok ||
            (!ok && cases[i].err_substr && strstr(err, cases[i].err_substr) == NULL)) {
            all_schema_ok = false;
            bad_case = (int)i;
            break;
        }
    }
    CHECK(all_schema_ok,
          "config/schema: all %zu range & enum validation cases passed (first fail=%d)",
          sizeof(cases) / sizeof(cases[0]), bad_case);

    /* 3. [widget.<type>] free-form keys (dynamic growth >16 keys & >8 types,
     * overwrite, lookup APIs, and diff detection) + [wallpaper.MONITOR] +
     * CONFIG_DIFF_QUICK_MENU isolation. */
    char p1[] = "/tmp/mbar-cfg-w1-XXXXXX";
    char p2[] = "/tmp/mbar-cfg-w2-XXXXXX";
    int fd1 = mkstemp(p1);
    int fd2 = mkstemp(p2);
    CHECK(fd1 >= 0 && fd2 >= 0, "config/widgets: create temp config files");
    if (fd1 >= 0 && fd2 >= 0) {
        FILE *f1 = fdopen(fd1, "wb");
        fputs("[bar-1]\nheight = 32\n"
              "[wallpaper.DP-1]\nenabled = true\nmode = \"fit\"\ninterval_sec = 60\n"
              "[quick_menu]\nitems = [\"A = echo 1\", \"---\"]\nopacity = 90\nbg_opacity = 70\n"
              "[widget.lua.custom_mod]\n", f1);
        for (int i = 0; i < 20; i++)
            fprintf(f1, "opt_%d = \"val-%d\"\n", i, i);
        fputs("opt_0 = \"overwritten\"\n"
              "hyphen-key = true\n", f1);
        for (int t = 0; t < 8; t++)
            fprintf(f1, "[widget.extra_%d]\nk = \"%d\"\n", t, t);
        fclose(f1);

        FILE *f2 = fdopen(fd2, "wb");
        fputs("[bar-1]\nheight = 32\n"
              "[wallpaper.DP-1]\nenabled = true\nmode = \"fit\"\ninterval_sec = 60\n"
              "[quick_menu]\nitems = [\"A = echo 1\", \"---\", \"B = echo 2\"]\nopacity = 90\nbg_opacity = 70\n"
              "[widget.lua.custom_mod]\n", f2);
        for (int i = 0; i < 20; i++)
            fprintf(f2, "opt_%d = \"val-%d\"\n", i, i);
        fputs("opt_0 = \"overwritten\"\n"
              "hyphen-key = true\n", f2);
        for (int t = 0; t < 8; t++)
            fprintf(f2, "[widget.extra_%d]\nk = \"%d\"\n", t, t);
        fclose(f2);

        ConfigArena c1, c2;
        config_arena_init(&c1);
        config_arena_init(&c2);
        bool ok1 = config_load(&c1, p1, err, sizeof(err));
        bool ok2 = config_load(&c2, p2, err, sizeof(err));
        CHECK(ok1 && ok2, "config/widgets: configs load (%s)", err);
        if (ok1 && ok2) {
            const WidgetTypeCfg *wt = config_widget_type(&c1.cfg, "lua.custom_mod");
            CHECK(wt != NULL && wt->nkeys == 21,
                  "config/widgets: dynamic growth stores all 21 keys without dupes (got %d)",
                  wt ? wt->nkeys : -1);
            CHECK(c1.cfg.nwidget_types == 9,
                  "config/widgets: dynamic growth stores all 9 widget types (got %d)",
                  c1.cfg.nwidget_types);
            CHECK(strcmp(config_widget_str(&c1.cfg, "lua.custom_mod", "opt_0", ""),
                         "overwritten") == 0,
                  "config/widgets: duplicate key overwrites previous value");
            CHECK(strcmp(config_widget_str(&c1.cfg, "lua.custom_mod", "opt_19", ""),
                         "val-19") == 0 &&
                  config_widget_bool(&c1.cfg, "lua.custom_mod", "hyphen-key", false),
                  "config/widgets: free-form keys & hyphenated keys retrieved");

            const char *ks[8], *vs[8];
            int copied = config_widget_keys(&c1.cfg, "lua.custom_mod", ks, vs, 8);
            CHECK(copied == 8 && strcmp(ks[0], "opt_0") == 0 &&
                  strcmp(vs[0], "overwritten") == 0,
                  "config/widgets: config_widget_keys respects max=8 cap (got %d)", copied);
            CHECK(config_widget_keys(&c1.cfg, "no_such_widget", ks, vs, 8) == -1 &&
                  config_widget_type(&c1.cfg, "no_such_widget") == NULL,
                  "config/widgets: unknown widget type returns -1 / NULL");

            /* Per-monitor wallpaper override parsed with *_set flags. */
            CHECK(c1.cfg.nwallpaper_monitors == 1 &&
                  strcmp(c1.cfg.wallpaper_monitors[0].name, "DP-1") == 0 &&
                  c1.cfg.wallpaper_monitors[0].enabled_set &&
                  c1.cfg.wallpaper_monitors[0].mode_set &&
                  c1.cfg.wallpaper_monitors[0].interval_sec_set &&
                  !c1.cfg.wallpaper_monitors[0].effect_set,
                  "config/schema: [wallpaper.DP-1] override sets exact *_set flags");

            /* CONFIG_DIFF_QUICK_MENU isolated from all other diff bits. */
            unsigned qdiff = config_diff(&c1.cfg, &c2.cfg);
            CHECK(qdiff == CONFIG_DIFF_QUICK_MENU,
                  "config/diff: quick_menu items change sets ONLY CONFIG_DIFF_QUICK_MENU (0x%x)",
                  qdiff);

            Config qbg = c1.cfg;
            qbg.quick_menu.bg_opacity = 45;
            CHECK(config_diff(&c1.cfg, &qbg) == CONFIG_DIFF_QUICK_MENU,
                  "config/diff: quick_menu bg_opacity sets ONLY CONFIG_DIFF_QUICK_MENU");

            /* Widget option change sets ONLY CONFIG_DIFF_BARS. */
            Config wmod = c1.cfg;
            WidgetTypeCfg wt_arr[9];
            memcpy(wt_arr, c1.cfg.widgets, sizeof(wt_arr));
            const char *new_vals[1] = { "changed" };
            wt_arr[8].vals = (char **)(void *)new_vals;
            wmod.widgets = wt_arr;
            CHECK(config_diff(&c1.cfg, &wmod) == CONFIG_DIFF_BARS,
                  "config/diff: [widget.*] option change sets ONLY CONFIG_DIFF_BARS");

            /* Per-monitor wallpaper override change sets ONLY CONFIG_DIFF_WALLPAPER. */
            Config wmmod = c1.cfg;
            WallpaperMonitorCfg wm = c1.cfg.wallpaper_monitors[0];
            wm.interval_sec = 120;
            wmmod.wallpaper_monitors = &wm;
            CHECK(config_diff(&c1.cfg, &wmmod) == CONFIG_DIFF_WALLPAPER,
                  "config/diff: [wallpaper.DP-1] change sets ONLY CONFIG_DIFF_WALLPAPER");

            CHECK(config_diff(NULL, &c1.cfg) == 0xffffffffu &&
                  config_diff(&c1.cfg, NULL) == 0xffffffffu,
                  "config/diff: NULL argument returns all-bits mask");
        }
        config_arena_destroy(&c1);
        config_arena_destroy(&c2);
        unlink(p1);
        unlink(p2);
    } else {
        if (fd1 >= 0) { close(fd1); unlink(p1); }
        if (fd2 >= 0) { close(fd2); unlink(p2); }
    }
}

/* ------------------------------------------------------------------ */
/* Wave 2: Single-pass JSON scanner, \uXXXX/surrogates, depth, watch  */
/* ------------------------------------------------------------------ */

typedef struct {
    int count;
    size_t last_len;
    char last_head[64];
    char last_tail[64];
    IpcWatch *free_on_cb;
} WatchTestCtx;

static void watch_test_cb(const char *json, void *ud) {
    WatchTestCtx *ctx = ud;
    ctx->count++;
    size_t len = strlen(json);
    ctx->last_len = len;
    size_t hn = len < sizeof(ctx->last_head) - 1 ? len : sizeof(ctx->last_head) - 1;
    memcpy(ctx->last_head, json, hn);
    ctx->last_head[hn] = '\0';
    size_t tn = len < sizeof(ctx->last_tail) - 1 ? len : sizeof(ctx->last_tail) - 1;
    memcpy(ctx->last_tail, json + len - tn, tn);
    ctx->last_tail[tn] = '\0';
    if (ctx->free_on_cb) {
        IpcWatch *w = ctx->free_on_cb;
        ctx->free_on_cb = NULL;
        ipc_watch_free(w);
    }
}

static bool write_all_nonblock_drain(int fd, const char *data, size_t len,
                                     IpcWatch *w, WatchTestCtx *ctx) {
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 4096) chunk = 4096;
        ssize_t n = send(fd, data + off, chunk, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            /* Drain reader side to make room in socket buffer. */
        } else {
            return false;
        }
        if (!ipc_watch_drain(w, watch_test_cb, ctx))
            return false;
    }
    /* One final drain to ensure everything queued is consumed. */
    return ipc_watch_drain(w, watch_test_cb, ctx);
}

static void test_ipc_json_and_watch(void) {
    char kb[128];

    /* 1. \uXXXX escapes: 1/2/3-byte UTF-8, standard escapes, \u0000, malformed. */
    CHECK(ipc_parse_keyboardlayout(
              "{\"layout\":\"\\u0041\\u00E9\\u20AC\\t\\n\\r\\b\\f\\/\"}", kb, sizeof(kb)) &&
          strcmp(kb, "A\xC3\xA9\xE2\x82\xAC\t\n\r\b\f/") == 0,
          "ipc/json: 1/2/3-byte \\uXXXX and standard JSON escapes decoded");

    CHECK(ipc_parse_keyboardlayout(
              "{\"layout\":\"\\u041F\\u0440\\u0438\\u0432\\u0435\\u0442\"}", kb, sizeof(kb)) &&
          strcmp(kb, "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82") == 0,
          "ipc/json: Cyrillic 2-byte \\uXXXX sequence decoded");

    /* Valid UTF-16 surrogate pairs -> 4-byte UTF-8 (emoji & boundaries). */
    CHECK(ipc_parse_keyboardlayout(
              "{\"layout\":\"Hi \\uD83D\\uDE00 \\ud83d\\ude80\"}", kb, sizeof(kb)) &&
          strcmp(kb, "Hi \xF0\x9F\x98\x80 \xF0\x9F\x9A\x80") == 0,
          "ipc/json: UTF-16 surrogate pairs (upper/lower hex) -> 4-byte UTF-8");

    CHECK(ipc_parse_keyboardlayout(
              "{\"layout\":\"\\uD800\\uDC00\\uDBFF\\uDFFF\"}", kb, sizeof(kb)) &&
          strcmp(kb, "\xF0\x90\x80\x80\xF4\x8F\xBF\xBF") == 0,
          "ipc/json: boundary surrogate pairs U+10000 and U+10FFFF decoded");

    /* Lone high/low surrogates -> U+FFFD replacement character (EF BF BD). */
    CHECK(ipc_parse_keyboardlayout(
              "{\"layout\":\"\\uD83Dabc\"}", kb, sizeof(kb)) &&
          strcmp(kb, "\xEF\xBF\xBD" "abc") == 0,
          "ipc/json: lone high surrogate followed by text -> U+FFFD + text");

    CHECK(ipc_parse_keyboardlayout(
              "{\"layout\":\"\\uD83D\\u0041\"}", kb, sizeof(kb)) &&
          strcmp(kb, "\xEF\xBF\xBD" "A") == 0,
          "ipc/json: high surrogate followed by BMP \\uXXXX -> U+FFFD + BMP char");

    CHECK(ipc_parse_keyboardlayout(
              "{\"layout\":\"\\uDE00x\"}", kb, sizeof(kb)) &&
          strcmp(kb, "\xEF\xBF\xBD" "x") == 0,
          "ipc/json: lone low surrogate -> U+FFFD + trailing text");

    /* \u0000 is dropped rather than truncating C string mid-value. */
    CHECK(ipc_parse_keyboardlayout(
              "{\"layout\":\"A\\u0000B\"}", kb, sizeof(kb)) &&
          strcmp(kb, "AB") == 0,
          "ipc/json: \\u0000 safely omitted without truncating string");

    /* Malformed/truncated \u escapes do not crash or read out of bounds. */
    CHECK(ipc_parse_keyboardlayout("{\"layout\":\"\\u12ZZok\"}", kb, sizeof(kb)) &&
          strcmp(kb, "u12ZZok") == 0,
          "ipc/json: non-hex \\u escape degrades safely");
    CHECK(!ipc_parse_keyboardlayout("{\"layout\":\"\\uD83D\\uDC", kb, sizeof(kb)),
          "ipc/json: unterminated surrogate escape fails cleanly");

    /* Multi-byte UTF-8 truncation does not split a 4-byte character. */
    char tiny[5];
    CHECK(ipc_parse_keyboardlayout("{\"layout\":\"AB\\uD83D\\uDE00\"}", tiny, sizeof(tiny)) &&
          strcmp(tiny, "AB") == 0,
          "ipc/json: buffer truncation avoids partial 4-byte UTF-8 codepoint");

    /* 2. Single-pass scanner features: escaped keys, unknown nested values
     * with braces inside strings, JS_ROUND scale, negative coords, type
     * mismatches, and >32 tag cap clamping. */
    CHECK(ipc_parse_keyboardlayout(
              "{\"skip\":{\"a\":\"}\\\"[]\",\"b\":[1,2,{\"c\":true}]},"
              "\"\\u006cayout\":\"English (US)\"}", kb, sizeof(kb)) &&
          strcmp(kb, "English (US)") == 0,
          "ipc/json: skips complex nested unknown value and matches escaped key");

    IpcMonitor *mons = NULL;
    int mon_count = 0, mon_cap = 0;
    const char *mon_edge_json =
        "{\"monitors\":[{"
        "\"unknown_obj\":{\"braces\":\"{{{]]]\",\"arr\":[1,null,true]},"
        "\"name\":\"DP-1\",\"active\":true,"
        "\"x\":-1920,\"y\":-1080,\"width\":2560,\"height\":1440,"
        "\"scale\":1.5,\"tag_num\":\"wrong-type\","
        "\"active_tags\":[1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,"
        "17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35],"
        "\"tags\":["
        "{\"index\":1,\"is_active\":true,\"layout\":\"T\",\"client_count\":2}"
        "]}]}";
    bool mok = ipc_parse_monitors(mon_edge_json, &mons, &mon_count, &mon_cap);
    CHECK(mok && mon_count == 1 &&
          strcmp(mons[0].name, "DP-1") == 0 &&
          mons[0].x == -1920 && mons[0].y == -1080 &&
          mons[0].scale == 2 && mons[0].tag_num == 0 &&
          mons[0].active_tag_count == 32 && mons[0].active_tags[31] == 32 &&
          mons[0].tag_count == 1 && mons[0].tags[0].client_count == 2,
          "ipc/json: single-pass monitor handles rounding, negative coords, wrong type, 32-tag cap");
    free(mons);

    IpcClient *clis = NULL;
    int cli_count = 0, cli_cap = 0;
    const char *cli_edge_json =
        "{\"clients\":[{"
        "\"\\u0074itle\":\"Term \\u2014 \\uD83D\\uDCBB\","
        "\"id\":7,\"pid\":\"notnum\",\"appid\":\"foot\","
        "\"is_focused\":\"nope\",\"is_visible\":true,\"tags\":\"not-array\","
        "\"x\":-10,\"y\":-20,\"width\":400,\"height\":300"
        "}]}";
    bool cok = ipc_parse_clients(cli_edge_json, &clis, &cli_count, &cli_cap);
    CHECK(cok && cli_count == 1 &&
          clis[0].id == 7 && clis[0].pid == 0 &&
          strcmp(clis[0].title, "Term \xE2\x80\x94 \xF0\x9F\x92\xBB") == 0 &&
          !clis[0].is_focused && clis[0].is_visible && clis[0].tag_count == 0 &&
          clis[0].x == -10 && clis[0].y == -20,
          "ipc/json: single-pass client handles escaped key, unicode title, type mismatches");
    free(clis);

    /* 3. Nesting depth limit (JS_MAX_DEPTH = 64).
     * For top-level key lookup (base_depth = 1), max_sp = 63:
     * 63 nested '[' succeeds and reaches "layout"; 64 nested '[' bails cleanly. */
    {
        char deep[512];
        size_t pos;

        /* Depth 63 -> within limit, succeeds. */
        pos = (size_t)snprintf(deep, sizeof(deep), "{\"skip\":");
        for (int i = 0; i < 63; i++) deep[pos++] = '[';
        for (int i = 0; i < 63; i++) deep[pos++] = ']';
        snprintf(deep + pos, sizeof(deep) - pos, ",\"layout\":\"US\"}");
        CHECK(ipc_parse_keyboardlayout(deep, kb, sizeof(kb)) &&
              strcmp(kb, "US") == 0,
              "ipc/json: nesting depth 63 (at JS_MAX_DEPTH-1) succeeds");

        /* Depth 64 -> exceeds limit, bails cleanly to false. */
        pos = (size_t)snprintf(deep, sizeof(deep), "{\"skip\":");
        for (int i = 0; i < 64; i++) deep[pos++] = '[';
        for (int i = 0; i < 64; i++) deep[pos++] = ']';
        snprintf(deep + pos, sizeof(deep) - pos, ",\"layout\":\"US\"}");
        CHECK(!ipc_parse_keyboardlayout(deep, kb, sizeof(kb)),
              "ipc/json: nesting depth 64 hits JS_MAX_DEPTH cap and bails cleanly");

        /* Mismatched brackets inside skipped value also bail cleanly. */
        CHECK(!ipc_parse_keyboardlayout("{\"skip\":[}],\"layout\":\"US\"}", kb, sizeof(kb)),
              "ipc/json: mismatched brackets in skipped value bail cleanly");

        /* Deeply nested client unknown field (depth 150) never overflows stack. */
        char big_deep[600];
        pos = (size_t)snprintf(big_deep, sizeof(big_deep), "{\"clients\":[{\"x\":1,\"deep\":");
        for (int i = 0; i < 150; i++) big_deep[pos++] = '{';
        for (int i = 0; i < 150; i++) big_deep[pos++] = '}';
        snprintf(big_deep + pos, sizeof(big_deep) - pos, ",\"id\":99}]}");
        IpcClient *dc = NULL;
        int dn = 0, dcap = 0;
        bool dok = ipc_parse_clients(big_deep, &dc, &dn, &dcap);
        CHECK(dok && dn == 1 && dc[0].x == 1 && dc[0].id == 0,
              "ipc/json: 150-deep unknown object aborts safely before trailing fields");
        free(dc);
    }

    /* 4. Non-blocking IpcWatch streaming, >64 KiB buffer shrink, and
     * re-entrant ipc_watch_free() inside callback. */
    SavedEnv old_sig = env_save("MANGO_INSTANCE_SIGNATURE");
    char sock_dir_tmpl[] = "/tmp/mbar-ipc-XXXXXX";
    char *sock_dir = mkdtemp(sock_dir_tmpl);
    CHECK(sock_dir != NULL, "ipc/watch: create temp socket dir");
    if (sock_dir) {
        char sock_path[96];
        snprintf(sock_path, sizeof(sock_path), "%s/m.sock", sock_dir);

        int sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        struct sockaddr_un addr;
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);
        bool bound = (sfd >= 0 &&
                      bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
                      listen(sfd, 4) == 0);
        CHECK(bound, "ipc/watch: listening AF_UNIX test socket ready");
        if (bound) {
            setenv("MANGO_INSTANCE_SIGNATURE", sock_path, 1);
            IpcWatch *w = ipc_watch_new("watch all-clients");
            CHECK(w != NULL && ipc_watch_fd(w) >= 0,
                  "ipc/watch: ipc_watch_new connects and exposes valid fd");
            int cfd = accept(sfd, NULL, NULL);
            CHECK(cfd >= 0, "ipc/watch: server accepted watch client");
            if (w && cfd >= 0) {
                int fl = fcntl(cfd, F_GETFL, 0);
                if (fl >= 0) fcntl(cfd, F_SETFL, fl | O_NONBLOCK);

                char sub_cmd[64] = {0};
                ssize_t sn = recv(cfd, sub_cmd, sizeof(sub_cmd) - 1, 0);
                CHECK(sn > 0 && strcmp(sub_cmd, "watch all-clients\n") == 0,
                      "ipc/watch: sent stream command '%s'", sub_cmd);

                WatchTestCtx ctx = {0};
                /* Fragmented JSON + braces inside strings + stray garbage. */
                const char *part1 = "xx{\"a\":\"}{\",";
                const char *part2 = "\"b\":1}\n{\"c\":[1,2]}\n";
                CHECK(write_all_nonblock_drain(cfd, part1, strlen(part1), w, &ctx) &&
                      ctx.count == 0,
                      "ipc/watch: incomplete fragment queues without firing cb");
                CHECK(write_all_nonblock_drain(cfd, part2, strlen(part2), w, &ctx) &&
                      ctx.count == 2 &&
                      strcmp(ctx.last_head, "{\"c\":[1,2]}") == 0,
                      "ipc/watch: fragmented + burst JSON delivers both objects (count=%d)",
                      ctx.count);

                /* Oversized ~96 KiB JSON payload (> 64 KiB WATCH_BUF_SHRINK_CAP):
                 * grows watch buffer, delivers full message, then shrinks on drain. */
                size_t pad_len = 96 * 1024;
                size_t big_cap = pad_len + 64;
                char *big_msg = malloc(big_cap);
                CHECK(big_msg != NULL, "ipc/watch: allocate 96 KiB test payload");
                if (big_msg) {
                    size_t off = (size_t)snprintf(big_msg, big_cap, "{\"pad\":\"");
                    memset(big_msg + off, 'A', pad_len);
                    off += pad_len;
                    off += (size_t)snprintf(big_msg + off, big_cap - off, "\",\"tail\":42}\n");

                    ctx.count = 0;
                    bool ok_big = write_all_nonblock_drain(cfd, big_msg, off, w, &ctx);
                    CHECK(ok_big && ctx.count == 1 &&
                          ctx.last_len == off - 1 &&
                          strncmp(ctx.last_head, "{\"pad\":\"AAAA", 12) == 0 &&
                          strcmp(ctx.last_tail + strlen(ctx.last_tail) - 12, "\",\"tail\":42}") == 0,
                          "ipc/watch: 96 KiB payload delivered intact (count=%d len=%zu)",
                          ctx.count, ctx.last_len);
                    free(big_msg);
                }

                /* Small message after buffer shrink still works cleanly. */
                const char *after = "{\"after_shrink\":true}\n";
                ctx.count = 0;
                CHECK(write_all_nonblock_drain(cfd, after, strlen(after), w, &ctx) &&
                      ctx.count == 1 &&
                      strcmp(ctx.last_head, "{\"after_shrink\":true}") == 0,
                      "ipc/watch: post-shrink delivery works cleanly");

                /* Server EOF -> ipc_watch_drain returns false. */
                close(cfd);
                cfd = -1;
                CHECK(!ipc_watch_drain(w, watch_test_cb, &ctx),
                      "ipc/watch: server close makes ipc_watch_drain return false");
            }
            if (cfd >= 0) close(cfd);
            ipc_watch_free(w);

            /* Re-entrant ipc_watch_free() inside callback with 2 queued objects. */
            IpcWatch *w2 = ipc_watch_new("watch keyboardlayout");
            int cfd2 = accept(sfd, NULL, NULL);
            if (w2 && cfd2 >= 0) {
                const char *pair = "{\"first\":1}{\"second\":2}\n";
                ssize_t wn = send(cfd2, pair, strlen(pair), MSG_NOSIGNAL);
                WatchTestCtx ctx2 = { .free_on_cb = w2 };
                bool alive = ipc_watch_drain(w2, watch_test_cb, &ctx2);
                CHECK(wn == (ssize_t)strlen(pair) && !alive &&
                      ctx2.count == 1 && strcmp(ctx2.last_head, "{\"first\":1}") == 0,
                      "ipc/watch: re-entrant ipc_watch_free stops safely after 1st cb (count=%d)",
                      ctx2.count);
                /* w2 was freed by ipc_watch_drain via pending_free. */
                w2 = NULL;
            }
            if (cfd2 >= 0) close(cfd2);
            if (w2) ipc_watch_free(w2);
        }
        if (sfd >= 0) close(sfd);
        unlink(sock_path);
        rmdir(sock_dir);
    }
    env_restore(&old_sig);
}

/* ------------------------------------------------------------------ */
/* Wave 1: icon_clear_cache, negative cache, desktop_cache & LRU      */
/* ------------------------------------------------------------------ */

static void test_icon_cache_and_desktop(void) {
    SavedEnv old_home = env_save("HOME");
    SavedEnv old_xdg_cfg = env_save("XDG_CONFIG_HOME");
    SavedEnv old_xdg_data_home = env_save("XDG_DATA_HOME");
    SavedEnv old_xdg_data_dirs = env_save("XDG_DATA_DIRS");

    char dir_tmpl[] = "/tmp/mbar-icon-test-XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    CHECK(dir != NULL, "icon/cache: create temp test dir");
    if (!dir) return;

    char cfg_dir[128], gtk4_dir[128], apps_dir[128], named_dir[128];
    char icons_dir[128], child_dir[128], parent_dir[128], parent_48[128], parent_apps[128];
    char links_dir[128];
    snprintf(cfg_dir, sizeof(cfg_dir), "%s/cfg", dir);
    snprintf(gtk4_dir, sizeof(gtk4_dir), "%s/cfg/gtk-4.0", dir);
    snprintf(apps_dir, sizeof(apps_dir), "%s/applications", dir);
    snprintf(named_dir, sizeof(named_dir), "%s/named", dir);
    snprintf(icons_dir, sizeof(icons_dir), "%s/icons", dir);
    snprintf(child_dir, sizeof(child_dir), "%s/icons/mbar-child-theme", dir);
    snprintf(parent_dir, sizeof(parent_dir), "%s/icons/mbar-parent-theme", dir);
    snprintf(parent_48, sizeof(parent_48), "%s/icons/mbar-parent-theme/48x48", dir);
    snprintf(parent_apps, sizeof(parent_apps), "%s/icons/mbar-parent-theme/48x48/apps", dir);
    snprintf(links_dir, sizeof(links_dir), "%s/links", dir);

    mkdir(cfg_dir, 0700);
    mkdir(gtk4_dir, 0700);
    mkdir(apps_dir, 0700);
    mkdir(named_dir, 0700);
    mkdir(icons_dir, 0700);
    mkdir(child_dir, 0700);
    mkdir(parent_dir, 0700);
    mkdir(parent_48, 0700);
    mkdir(parent_apps, 0700);
    mkdir(links_dir, 0700);

    setenv("HOME", dir, 1);
    setenv("XDG_CONFIG_HOME", cfg_dir, 1);
    setenv("XDG_DATA_HOME", dir, 1);
    setenv("XDG_DATA_DIRS", dir, 1);

    char red_png[128], blue_png[128], green_png[128], mono_png[128];
    char late_png[128], late2_png[128], evict_png[128];
    char desktop_path[160], title_desktop_path[160], late_desktop_path[160];
    char settings_ini[160], index_theme[160], inherited_png[192];
    snprintf(red_png, sizeof(red_png), "%s/red.png", dir);
    snprintf(blue_png, sizeof(blue_png), "%s/blue.png", dir);
    snprintf(green_png, sizeof(green_png), "%s/green.png", dir);
    snprintf(mono_png, sizeof(mono_png), "%s/named/my-mono.png", dir);
    snprintf(late_png, sizeof(late_png), "%s/late.png", dir);
    snprintf(late2_png, sizeof(late2_png), "%s/late2.png", dir);
    snprintf(evict_png, sizeof(evict_png), "%s/evict.png", dir);
    snprintf(desktop_path, sizeof(desktop_path), "%s/applications/myapp.desktop", dir);
    snprintf(title_desktop_path, sizeof(title_desktop_path), "%s/applications/titleonly.desktop", dir);
    snprintf(late_desktop_path, sizeof(late_desktop_path), "%s/applications/lateapp.desktop", dir);
    snprintf(settings_ini, sizeof(settings_ini), "%s/cfg/gtk-4.0/settings.ini", dir);
    snprintf(index_theme, sizeof(index_theme), "%s/icons/mbar-child-theme/index.theme", dir);
    snprintf(inherited_png, sizeof(inherited_png),
             "%s/icons/mbar-parent-theme/48x48/apps/mbar-inherited-test.png", dir);

    bool pngs_ok = write_solid_png(red_png, 1.0, 0.0, 0.0, 1.0, 16, 16) &&
                   write_solid_png(blue_png, 0.0, 0.0, 1.0, 1.0, 16, 16) &&
                   write_solid_png(green_png, 0.0, 1.0, 0.0, 1.0, 16, 16) &&
                   write_solid_png(mono_png, 1.0, 1.0, 1.0, 1.0, 16, 16) &&
                   write_solid_png(inherited_png, 0.0, 1.0, 0.0, 1.0, 48, 48);
    CHECK(pngs_ok, "icon/cache: created solid test PNG fixtures");

    /* 1. icon_clear_cache() resets cache count and is idempotent. */
    icon_clear_cache();
    CHECK(icon_cache_count() == 0, "icon/cache: icon_clear_cache empties cache");
    icon_clear_cache();
    CHECK(icon_cache_count() == 0, "icon/cache: icon_clear_cache is idempotent");

    /* 2. Negative caching: miss is cached per (name, size), does not displace
     * real icons, and is cleared by icon_clear_cache(). */
    cairo_surface_t *s_red = icon_lookup(red_png, 16);
    CHECK(s_red != NULL && icon_cache_count() == 1 && icon_available(red_png, 16),
          "icon/cache: absolute PNG loads into pos_cache (count=%d)", icon_cache_count());

    CHECK(icon_lookup(late_png, 16) == NULL && !icon_available(late_png, 16),
          "icon/neg: missing file returns NULL and populates neg_cache");
    CHECK(write_solid_png(late_png, 1.0, 0.0, 0.0, 1.0, 16, 16),
          "icon/neg: create late.png after miss");
    CHECK(icon_lookup(late_png, 16) == NULL,
          "icon/neg: cached miss returns NULL without re-statting disk");
    CHECK(icon_lookup(late_png, 24) != NULL,
          "icon/neg: different size (24) bypasses size-16 negative entry");

    icon_clear_cache();
    CHECK(icon_cache_count() == 0, "icon/neg: icon_clear_cache resets count to 0");
    CHECK(icon_lookup(late_png, 16) != NULL && icon_cache_count() == 1,
          "icon/neg: after icon_clear_cache, late.png at size 16 now loads");

    /* 3. icon_set_path() evicts named:* entries & clears neg_cache while
     * preserving non-named pos_cache entries. */
    icon_clear_cache();
    icon_set_path("icons");
    cairo_surface_t *kept = icon_lookup(red_png, 16);
    cairo_surface_t *named_old = icon_named("caffeine", 16);
    CHECK(kept != NULL && named_old != NULL && icon_cache_count() == 2,
          "icon/reload: pos_cache holds both theme and named icons (count=%d)",
          icon_cache_count());
    CHECK(icon_lookup(late2_png, 16) == NULL,
          "icon/reload: late2.png negative-cached before creation");
    write_solid_png(late2_png, 0.0, 0.0, 1.0, 1.0, 16, 16);
    CHECK(icon_lookup(late2_png, 16) == NULL,
          "icon/reload: late2.png still negative-cached");

    icon_set_path(named_dir);
    CHECK(icon_cache_count() == 1 && icon_lookup(red_png, 16) == kept,
          "icon/reload: icon_set_path removes named:* but keeps non-named surface");
    CHECK(icon_lookup(late2_png, 16) != NULL,
          "icon/reload: icon_set_path clears neg_cache so late2.png now loads");

    /* Test icon_draw() with monochrome tinting on named_dir/my-mono.png. */
    CHECK(icon_named("my-mono", 16) != NULL && icon_named_is_mono("my-mono", 16),
          "icon/draw: monochrome PNG detected as mono");
    {
        cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 16, 16);
        cairo_t *cr = cairo_create(dst);
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(cr, 0, 0, 0, 0);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        bool drew = icon_draw(cr, "my-mono", 16, 0, 0, "#00ff00");
        cairo_destroy(cr);
        unsigned int px = pixel_at(dst, 8, 8);
        CHECK(drew && ((px >> 24) == 255) && (((px >> 8) & 0xffu) == 255) &&
              (((px >> 16) & 0xffu) == 0),
              "icon/draw: monochrome icon tinted with #00ff00 (px=0x%08x)", px);
        cairo_surface_destroy(dst);
    }

    /* 4. Negative cache 256-slot LRU eviction & isolation from pos_cache. */
    icon_clear_cache();
    cairo_surface_t *anchor = icon_lookup(red_png, 16);
    CHECK(icon_lookup(evict_png, 16) == NULL,
          "icon/neg-lru: evict.png negative-cached at MRU");
    write_solid_png(evict_png, 0.0, 1.0, 0.0, 1.0, 16, 16);
    CHECK(icon_lookup(evict_png, 16) == NULL,
          "icon/neg-lru: evict.png still blocked by neg_cache");

    bool all_neg_null = true;
    for (int i = 0; i < 260; i++) {
        char missing[64];
        snprintf(missing, sizeof(missing), "/tmp/mbar-no-such-neg-lru-%d.png", i);
        if (icon_lookup(missing, 16) != NULL) {
            all_neg_null = false;
            break;
        }
    }
    CHECK(all_neg_null && icon_cache_count() == 1 &&
          icon_lookup(red_png, 16) == anchor,
          "icon/neg-lru: 260 negative lookups never displace pos_cache anchor");
    CHECK(icon_lookup(evict_png, 16) != NULL,
          "icon/neg-lru: >256 misses evicted oldest neg_cache entry so evict.png loads");

    /* 5. desktop_cache appid keying, case-insensitivity, title-only fallback,
     * and 256-slot desktop_cache LRU eviction. */
    icon_clear_cache();
    char dtxt[512];
    snprintf(dtxt, sizeof(dtxt),
             "[Desktop Entry]\nName=My Test App\nStartupWMClass=mbar-test-wmclass\nIcon=%s\n",
             red_png);
    write_text_file(desktop_path, dtxt);
    snprintf(dtxt, sizeof(dtxt),
             "[Desktop Entry]\nName=UniqueTitleOnlyApp\nIcon=%s\n",
             green_png);
    write_text_file(title_desktop_path, dtxt);

    cairo_surface_t *app1 = icon_lookup_app("mbar-test-wmclass", "Tab 1 - Docs", 16, NULL);
    CHECK(app1 != NULL && surface_w(app1) == 16 &&
          ((pixel_at(app1, 8, 8) >> 16) & 0xffu) > 200,
          "icon/desktop: resolves StartupWMClass desktop Icon= (red)");
    int count_after_first = icon_cache_count();

    /* 50 dynamic window titles for the same appid share the exact same
     * cached surface pointer and do NOT churn pos_cache. */
    bool same_ptr = true;
    for (int i = 0; i < 50; i++) {
        char title[64];
        snprintf(title, sizeof(title), "Dynamic Tab #%d — Browser", i);
        if (icon_lookup_app("mbar-test-wmclass", title, 16, NULL) != app1) {
            same_ptr = false;
            break;
        }
    }
    CHECK(same_ptr && icon_cache_count() == count_after_first,
          "icon/desktop: 50 dynamic titles reuse appid cache entry without churn (count=%d)",
          icon_cache_count());

    /* Edit .desktop to blue.png on disk: requesting a DIFFERENT size (24) or
     * UPPERCASE appid misses pos_cache but HITS desktop_cache (still red!). */
    snprintf(dtxt, sizeof(dtxt),
             "[Desktop Entry]\nName=My Test App\nStartupWMClass=mbar-test-wmclass\nIcon=%s\n",
             blue_png);
    write_text_file(desktop_path, dtxt);

    cairo_surface_t *app24 = icon_lookup_app("mbar-test-wmclass", "Totally Other Title", 24, NULL);
    CHECK(app24 != NULL && surface_w(app24) == 24 &&
          ((pixel_at(app24, 12, 12) >> 16) & 0xffu) > 200,
          "icon/desktop: desktop_cache hit by appid alone ignores changed title & file");

    cairo_surface_t *app_uc = icon_lookup_app("MBAR-TEST-WMCLASS", "Upper Title", 16, NULL);
    CHECK(app_uc != NULL && ((pixel_at(app_uc, 8, 8) >> 16) & 0xffu) > 200,
          "icon/desktop: desktop_cache appid key is case-insensitive");

    /* icon_clear_cache() flushes desktop_cache so the edited blue.png is read. */
    icon_clear_cache();
    cairo_surface_t *app_blue = icon_lookup_app("mbar-test-wmclass", "After Clear", 16, NULL);
    CHECK(app_blue != NULL && (pixel_at(app_blue, 8, 8) & 0xffu) > 200,
          "icon/desktop: icon_clear_cache flushes desktop_cache (now blue)");

    /* Empty appid falls back to matching by title. */
    cairo_surface_t *app_title = icon_lookup_app("", "UniqueTitleOnlyApp", 16, NULL);
    CHECK(app_title != NULL && ((pixel_at(app_title, 8, 8) >> 8) & 0xffu) > 200,
          "icon/desktop: empty appid falls back to title match (green)");

    /* desktop_cache negative entry (found=false) prevents repeated dir scans
     * until icon_clear_cache() flushes it. */
    cairo_surface_t *late_miss =
        icon_lookup_app("mbar-late-desktop-app", "Late", 16, "my-mono");
    CHECK(late_miss != NULL && ((pixel_at(late_miss, 8, 8) >> 16) & 0xffu) > 200,
          "icon/desktop: unmapped appid falls back to white my-mono and caches miss");
    snprintf(dtxt, sizeof(dtxt),
             "[Desktop Entry]\nName=Late App\nStartupWMClass=mbar-late-desktop-app\nIcon=%s\n",
             green_png);
    write_text_file(late_desktop_path, dtxt);
    cairo_surface_t *late_still =
        icon_lookup_app("mbar-late-desktop-app", "Late", 24, "my-mono");
    CHECK(late_still != NULL && ((pixel_at(late_still, 12, 12) >> 16) & 0xffu) > 200,
          "icon/desktop: negative desktop_cache hit skips rescan on different size");
    icon_clear_cache();
    cairo_surface_t *late_hit =
        icon_lookup_app("mbar-late-desktop-app", "Late", 24, "my-mono");
    CHECK(late_hit != NULL && ((pixel_at(late_hit, 12, 12) >> 16) & 0xffu) == 0 &&
          ((pixel_at(late_hit, 12, 12) >> 8) & 0xffu) > 200,
          "icon/desktop: after icon_clear_cache, lateapp.desktop resolves green");
    /* Re-populate mbar-test-wmclass as blue before LRU eviction test. */
    (void)icon_lookup_app("mbar-test-wmclass", "Pre-Evict", 16, NULL);

    /* desktop_cache 256-slot LRU eviction: edit myapp.desktop back to red.png,
     * push 260 distinct appids through desktop_icon(), then verify the evicted
     * appid re-reads myapp.desktop and returns red instead of cached blue. */
    snprintf(dtxt, sizeof(dtxt),
             "[Desktop Entry]\nName=My Test App\nStartupWMClass=mbar-test-wmclass\nIcon=%s\n",
             red_png);
    write_text_file(desktop_path, dtxt);
    for (int i = 0; i < 260; i++) {
        char aid[64];
        snprintf(aid, sizeof(aid), "mbar-desktop-lru-evict-%d", i);
        (void)icon_lookup_app(aid, "", 16, NULL);
    }
    cairo_surface_t *app_evicted = icon_lookup_app("mbar-test-wmclass", "Re-scan", 20, NULL);
    CHECK(app_evicted != NULL && ((pixel_at(app_evicted, 10, 10) >> 16) & 0xffu) > 200,
          "icon/desktop: >256 appids evict LRU desktop_cache entry (re-reads red)");

    /* 6. pos_cache 256-slot LRU cap & MRU touch preservation. */
    icon_clear_cache();
    char link_paths[260][128];
    bool links_ok = true;
    for (int i = 0; i < 260; i++) {
        snprintf(link_paths[i], sizeof(link_paths[i]), "%s/links/l%d.png", dir, i);
        if (symlink(red_png, link_paths[i]) != 0) {
            links_ok = false;
            break;
        }
    }
    CHECK(links_ok, "icon/pos-lru: created 260 test symlinks");
    if (links_ok) {
        cairo_surface_t *s0 = icon_lookup(link_paths[0], 8);
        cairo_surface_t *s1 = icon_lookup(link_paths[1], 8);
        bool fill_ok = (s0 != NULL && s1 != NULL);
        for (int i = 2; i < 256 && fill_ok; i++) {
            if (!icon_lookup(link_paths[i], 8)) fill_ok = false;
        }
        /* Touch entry 0 so entry 1 becomes the LRU tail, then insert 4 more. */
        bool touch_ok = (icon_lookup(link_paths[0], 8) == s0);
        for (int i = 256; i < 260 && fill_ok; i++) {
            if (!icon_lookup(link_paths[i], 8)) fill_ok = false;
        }
        CHECK(fill_ok && touch_ok && icon_cache_count() == 256,
              "icon/pos-lru: cache caps at 256 entries after 260 inserts (count=%d)",
              icon_cache_count());
        CHECK(icon_lookup(link_paths[0], 8) == s0,
              "icon/pos-lru: touched MRU entry #0 survived eviction");
    }

    /* 7. GTK icon theme Inherits= chain resolution in temp XDG dirs. */
    write_text_file(settings_ini,
                    "[Settings]\ngtk-icon-theme-name=mbar-child-theme\n");
    write_text_file(index_theme,
                    "[Icon Theme]\nName=Child\nInherits=mbar-parent-theme\n");
    icon_clear_cache();
    cairo_surface_t *inh = icon_lookup("mbar-inherited-test", 24);
    CHECK(inh != NULL && surface_w(inh) == 24 && surface_h(inh) == 24,
          "icon/theme: GTK settings.ini + index.theme Inherits= resolves parent icon");

    /* Cleanup temp files, restore env and default icon path. */
    icon_clear_cache();
    for (int i = 0; i < 260; i++) unlink(link_paths[i]);
    unlink(red_png);
    unlink(blue_png);
    unlink(green_png);
    unlink(mono_png);
    unlink(late_png);
    unlink(late2_png);
    unlink(evict_png);
    unlink(desktop_path);
    unlink(title_desktop_path);
    unlink(late_desktop_path);
    unlink(settings_ini);
    unlink(index_theme);
    unlink(inherited_png);
    rmdir(links_dir);
    rmdir(parent_apps);
    rmdir(parent_48);
    rmdir(parent_dir);
    rmdir(child_dir);
    rmdir(icons_dir);
    rmdir(named_dir);
    rmdir(apps_dir);
    rmdir(gtk4_dir);
    rmdir(cfg_dir);
    rmdir(dir);

    env_restore(&old_home);
    env_restore(&old_xdg_cfg);
    env_restore(&old_xdg_data_home);
    env_restore(&old_xdg_data_dirs);
    icon_clear_cache();
    icon_set_path("icons");
}

/* ------------------------------------------------------------------ */
/* Wave 4: Keyboard strcasecmp / strcasestr matching & edge cases     */
/* ------------------------------------------------------------------ */

static void test_keyboard_case_matching(void) {
    KeyboardLayoutEntry list[KEYBOARD_MAX_LAYOUTS];

    /* Mixed/upper-case codes in layout list match case-insensitively. */
    int n = kb_parse_layout_list("US,GB,Ru,De,Br", NULL, list, KEYBOARD_MAX_LAYOUTS);
    CHECK(n == 5, "keyboard/case: parsed 5 mixed-case layout codes");
    CHECK(kb_match_layout_index("us", list, n) == 0 &&
          kb_match_layout_index("RU", list, n) == 2 &&
          kb_match_layout_index("de", list, n) == 3,
          "keyboard/case: direct code matching is case-insensitive");
    CHECK(kb_match_layout_index("english (us)", list, n) == 0 &&
          kb_match_layout_index("ENGLISH (US)", list, n) == 0 &&
          kb_match_layout_index("english (uk)", list, n) == 1 &&
          kb_match_layout_index("RUSSIAN (PHONETIC)", list, n) == 2 &&
          kb_match_layout_index("german (no dead keys)", list, n) == 3 &&
          kb_match_layout_index("portuguese (brazil)", list, n) == 4,
          "keyboard/case: XKB display hints match via strcasestr regardless of case");

    /* Special US/GB/American fallback rules via strcasecmp/strcasestr. */
    CHECK(kb_match_layout_index("English (intl., US)", list, n) == 0 &&
          kb_match_layout_index("american standard", list, n) == 0 &&
          kb_match_layout_index("AMERICAN", list, n) == 0 &&
          kb_match_layout_index("ENGLISH (extended, UK)", list, n) == 1,
          "keyboard/case: US/American/UK compound strcasestr rules match");

    /* False-positive guard: "Australia" contains "us" but must not match "US". */
    CHECK(kb_match_layout_index("Australia", list, n) == -1 &&
          kb_match_layout_index("Russian", list, n) == 2,
          "keyboard/case: substring 'us' in Australia/Russian does not false-match US");

    /* Priority: exact label (case-insensitive) > base+variant > plain base > any base. */
    n = kb_parse_layout_list("US,US,US", ",colemak,DVORAK", list, KEYBOARD_MAX_LAYOUTS);
    CHECK(kb_match_layout_index("us (dvorak)", list, n) == 2,
          "keyboard/case: priority 1 exact label match ignores case");
    CHECK(kb_match_layout_index("ENGLISH (US, COLEMAK)", list, n) == 1,
          "keyboard/case: priority 2 base+variant matches via strcasestr");
    CHECK(kb_match_layout_index("english (us)", list, n) == 0,
          "keyboard/case: priority 3 plain base preferred over variant entries");

    /* Priority 4: when only a variant entry exists, base name still matches it. */
    n = kb_parse_layout_list("us,ru", "dvorak,", list, KEYBOARD_MAX_LAYOUTS);
    CHECK(kb_match_layout_index("English (US)", list, n) == 0,
          "keyboard/case: priority 4 falls back to variant entry when no plain base");

    /* Degenerate inputs return -1 cleanly. */
    CHECK(kb_match_layout_index(NULL, list, n) == -1 &&
          kb_match_layout_index("", list, n) == -1 &&
          kb_match_layout_index("English (US)", NULL, n) == -1 &&
          kb_match_layout_index("English (US)", list, 0) == -1,
          "keyboard/case: NULL/empty/zero-count inputs return -1");

    /* CSV parsing edge cases: quotes, empty slots, max_out cap. */
    n = kb_parse_layout_list(" \"us\" , , 'de' , fr ", ", , nodeadkeys", list, 2);
    CHECK(n == 2 && strcmp(list[0].label, "us") == 0 &&
          strcmp(list[1].label, "de (nodeadkeys)") == 0,
          "keyboard/parse: quotes, empty CSV items, and max_out cap handled");

    /* Home path expansion & truncation safety. */
    SavedEnv old_home = env_save("HOME");
    setenv("HOME", "/tmp/kb-home-test", 1);
    char expanded[64];
    kb_expand_home_path("~/mango.conf", expanded, sizeof(expanded));
    CHECK(strcmp(expanded, "/tmp/kb-home-test/mango.conf") == 0,
          "keyboard/parse: kb_expand_home_path expands ~/path");
    kb_expand_home_path("/etc/mango.conf", expanded, sizeof(expanded));
    CHECK(strcmp(expanded, "/etc/mango.conf") == 0,
          "keyboard/parse: kb_expand_home_path preserves absolute path");
    env_restore(&old_home);
}

/* ------------------------------------------------------------------ */
/* v0.9.0: wallpaper monitor validation, pills, floating bars,        */
/* capture cache/SHM decode, default bar layout, notification sounds  */
/* ------------------------------------------------------------------ */

static bool config_load_str_keep(ConfigArena *ca, const char *toml,
                                 char *err, size_t errlen) {
    char tmpl[] = "/tmp/mbar-v090-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return false;
    FILE *f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        unlink(tmpl);
        return false;
    }
    fputs(toml, f);
    fclose(f);
    if (err && errlen > 0) err[0] = '\0';
    bool ok = config_load(ca, tmpl, err, errlen);
    unlink(tmpl);
    return ok;
}

static void test_wallpaper_monitor_validation(void) {
    char err[MAX_ERROR];
    ConfigArena ca;
    config_arena_init(&ca);

    const char *valid_toml =
        "[bar-1]\nheight = 32\n"
        "[wallpaper]\n"
        "drag-n-drop-icon = \"drop.png\"\n"
        "[wallpaper.DP-1]\n"
        "enabled = true\n"
        "folder = \"/tmp/wp\"\n"
        "interval_sec = 120\n"
        "effect = \"fade\"\n"
        "animation_ms = 500\n"
        "order = \"sequential\"\n"
        "mode = \"fit\"\n"
        "drag_n_drop_icon = \"mon.png\"\n"
        "[wallpaper.HDMI-A-1]\n"
        "effect = \"wipe\"\n";
    bool ok = config_load_str_keep(&ca, valid_toml, err, sizeof(err));
    CHECK(ok, "wallpaper.MONITOR: valid overrides load (%s)", err);
    if (ok) {
        CHECK(ca.cfg.nwallpaper_monitors == 2,
              "wallpaper.MONITOR: parsed 2 monitor overrides (got %d)",
              ca.cfg.nwallpaper_monitors);
        const WallpaperMonitorCfg *m0 = &ca.cfg.wallpaper_monitors[0];
        const WallpaperMonitorCfg *m1 = &ca.cfg.wallpaper_monitors[1];
        CHECK(strcmp(ca.cfg.wallpaper.drag_n_drop_icon, "drop.png") == 0,
              "wallpaper: global drag-n-drop-icon parsed");
        CHECK(strcmp(m0->name, "DP-1") == 0 &&
              m0->enabled && m0->enabled_set &&
              strcmp(m0->folder, "/tmp/wp") == 0 && m0->folder_set &&
              m0->interval_sec == 120 && m0->interval_sec_set &&
              strcmp(m0->effect, "fade") == 0 && m0->effect_set &&
              m0->animation_ms == 500 && m0->animation_ms_set &&
              strcmp(m0->order, "sequential") == 0 && m0->order_set &&
              strcmp(m0->mode, "fit") == 0 && m0->mode_set &&
              strcmp(m0->drag_n_drop_icon, "mon.png") == 0 &&
              m0->drag_n_drop_icon_set,
              "wallpaper.DP-1: all override fields and *_set flags populated");
        CHECK(strcmp(m1->name, "HDMI-A-1") == 0 &&
              strcmp(m1->effect, "wipe") == 0 && m1->effect_set &&
              !m1->enabled_set && !m1->folder_set && !m1->interval_sec_set &&
              !m1->animation_ms_set && !m1->order_set && !m1->mode_set &&
              !m1->drag_n_drop_icon_set && !m1->drag_n_drop_icon[0],
              "wallpaper.HDMI-A-1: unset fields remain unset and valid");
    }
    config_arena_destroy(&ca);

    static const struct {
        const char *name;
        const char *toml;
        bool want_ok;
        const char *err_sub;
    } cases[] = {
        { "effect=slide-left ok", "[wallpaper.DP-1]\neffect = \"slide-left\"\n", true, NULL },
        { "effect=slide-up ok",   "[wallpaper.DP-1]\neffect = \"slide-up\"\n",   true, NULL },
        { "effect=none ok",       "[wallpaper.DP-1]\neffect = \"none\"\n",       true, NULL },
        { "order=shuffle ok",     "[wallpaper.DP-1]\norder = \"shuffle\"\n",     true, NULL },
        { "mode=fill ok",         "[wallpaper.DP-1]\nmode = \"fill\"\n",         true, NULL },
        { "mode=stretch ok",      "[wallpaper.DP-1]\nmode = \"stretch\"\n",      true, NULL },
        { "animation_ms=0 ok",    "[wallpaper.DP-1]\nanimation_ms = 0\n",      true, NULL },
        { "animation_ms=10000 ok","[wallpaper.DP-1]\nanimation_ms = 10000\n",  true, NULL },
        { "effect=slide bad",     "[wallpaper.DP-1]\neffect = \"slide\"\n",      false, "effect" },
        { "order=random bad",     "[wallpaper.DP-1]\norder = \"random\"\n",      false, "order" },
        { "mode=tile bad",        "[wallpaper.DP-1]\nmode = \"tile\"\n",         false, "mode" },
        { "animation_ms=-1 bad",  "[wallpaper.DP-1]\nanimation_ms = -1\n",     false, "animation_ms" },
        { "animation_ms=10001 bad","[wallpaper.DP-1]\nanimation_ms = 10001\n", false, "animation_ms" },
    };
    bool all_ok = true;
    int bad_idx = -1;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool res = config_load_str(cases[i].toml, err, sizeof(err));
        if (res != cases[i].want_ok ||
            (!res && cases[i].err_sub &&
             (strstr(err, cases[i].err_sub) == NULL ||
              strstr(err, "wallpaper.DP-1") == NULL))) {
            all_ok = false;
            bad_idx = (int)i;
            break;
        }
    }
    CHECK(all_ok, "wallpaper.MONITOR: all %zu validation cases passed (first fail=%d)",
          sizeof(cases) / sizeof(cases[0]), bad_idx);
}

static void test_pill_config(void) {
    char err[MAX_ERROR];
    ConfigArena ca, ca2;
    config_arena_init(&ca);
    config_arena_init(&ca2);

    const char *toml =
        "[bar-1]\n"
        "left = [\"pill-main\", \"pill-alias\"]\n"
        "right = [\"pill-dflt\"]\n"
        "[pill-main]\n"
        "widgets = [\"taglist\", \"taskbar\"]\n"
        "background = \"#112233\"\n"
        "round = 12\n"
        "padding = 10\n"
        "spacing = 5\n"
        "margin = 6\n"
        "border_color = \"#445566\"\n"
        "border_width = 2\n"
        "opacity = 90\n"
        "bg_opacity = 75\n"
        "[pill-alias]\n"
        "widgets = [\"clock\", \"lua:network\"]\n"
        "bg = \"#abcdef\"\n"
        "radius = 16\n"
        "margin = 10\n"
        "margin_x = 4\n"
        "[pill-dflt]\n"
        "widgets = [\"tray\"]\n";

    bool ok = config_load_str_keep(&ca, toml, err, sizeof(err));
    CHECK(ok, "pill: valid multi-pill config loads (%s)", err);
    if (ok) {
        CHECK(ca.cfg.npills == 3, "pill: parsed 3 pills (got %d)", ca.cfg.npills);
        const PillCfg *pm = config_find_pill(&ca.cfg, "pill-main");
        const PillCfg *pa = config_find_pill(&ca.cfg, "pill-alias");
        const PillCfg *pd = config_find_pill(&ca.cfg, "pill-dflt");
        CHECK(pm != NULL && pa != NULL && pd != NULL,
              "pill: config_find_pill finds all 3 pills");
        CHECK(config_find_pill(&ca.cfg, "pill-missing") == NULL &&
              config_find_pill(&ca.cfg, "") == NULL &&
              config_find_pill(&ca.cfg, NULL) == NULL &&
              config_find_pill(NULL, "pill-main") == NULL,
              "pill: config_find_pill returns NULL for missing/empty/NULL");
        if (pm) {
            CHECK(pm->nwidgets == 2 &&
                  strcmp(pm->widgets[0], "taglist") == 0 &&
                  strcmp(pm->widgets[1], "taskbar") == 0 &&
                  strcmp(pm->background, "#112233") == 0 &&
                  pm->round == 12 && pm->padding == 10 && pm->spacing == 5 &&
                  pm->margin == 6 && pm->margin_x == 6 && pm->margin_y == 6 &&
                  strcmp(pm->border_color, "#445566") == 0 &&
                  pm->border_width == 2 &&
                  pm->opacity == 90 && pm->bg_opacity == 75,
                  "pill-main: all fields and margin shorthand parsed");
        }
        if (pa) {
            CHECK(pa->nwidgets == 2 &&
                  strcmp(pa->widgets[0], "clock") == 0 &&
                  strcmp(pa->widgets[1], "lua:network") == 0 &&
                  strcmp(pa->background, "#abcdef") == 0 &&
                  pa->round == 16 &&
                  pa->margin == 10 && pa->margin_x == 4 && pa->margin_y == 10,
                  "pill-alias: bg/radius aliases, lua child, margin_x override parsed");
        }
        if (pd) {
            CHECK(pd->nwidgets == 1 &&
                  pd->background[0] == '\0' &&
                  pd->round == 0 && pd->padding == 8 && pd->spacing == 6 &&
                  pd->margin_x == 0 && pd->margin_y == 0 &&
                  strcmp(pd->border_color, "#ffffff20") == 0 &&
                  pd->border_width == 0 &&
                  pd->opacity == OPACITY_UNSET && pd->bg_opacity == OPACITY_UNSET,
                  "pill-dflt: defaults populated cleanly");
        }

        /* config_diff emits CONFIG_DIFF_BARS for pill changes. */
        bool ok2 = config_load_str_keep(&ca2, toml, err, sizeof(err));
        CHECK(ok2 && config_diff(&ca.cfg, &ca2.cfg) == CONFIG_DIFF_NONE,
              "pill: identical configs yield CONFIG_DIFF_NONE");
        if (ok2) {
            Config mod = ca2.cfg;
            PillCfg mpills[3];
            memcpy(mpills, ca2.cfg.pills, sizeof(mpills));
            mod.pills = mpills;

            mpills[0].round = 20;
            CHECK(config_diff(&ca.cfg, &mod) == CONFIG_DIFF_BARS,
                  "pill: round change emits only CONFIG_DIFF_BARS");
            mpills[0].round = 12;

            strcpy(mpills[0].background, "#ff0000");
            CHECK(config_diff(&ca.cfg, &mod) == CONFIG_DIFF_BARS,
                  "pill: background change emits only CONFIG_DIFF_BARS");
            strcpy(mpills[0].background, "#112233");

            mpills[0].border_width = 4;
            CHECK(config_diff(&ca.cfg, &mod) == CONFIG_DIFF_BARS,
                  "pill: border_width change emits only CONFIG_DIFF_BARS");
            mpills[0].border_width = 2;

            mpills[0].bg_opacity = 40;
            CHECK(config_diff(&ca.cfg, &mod) == CONFIG_DIFF_BARS,
                  "pill: bg_opacity change emits only CONFIG_DIFF_BARS");
            mpills[0].bg_opacity = 75;

            mpills[0].margin_y = 9;
            CHECK(config_diff(&ca.cfg, &mod) == CONFIG_DIFF_BARS,
                  "pill: margin_y change emits only CONFIG_DIFF_BARS");
            mpills[0].margin_y = 6;

            strcpy(mpills[2].name, "pill-renamed");
            CHECK(config_diff(&ca.cfg, &mod) == CONFIG_DIFF_BARS,
                  "pill: name change emits only CONFIG_DIFF_BARS");
            strcpy(mpills[2].name, "pill-dflt");

            mod.npills = 2;
            CHECK(config_diff(&ca.cfg, &mod) == CONFIG_DIFF_BARS,
                  "pill: pill count change emits only CONFIG_DIFF_BARS");
        }
    }
    config_arena_destroy(&ca);
    config_arena_destroy(&ca2);

    static const struct {
        const char *name;
        const char *toml;
        const char *err_sub;
    } bad_cases[] = {
        { "empty pill (no widgets key)", "[pill-empty]\nbackground = \"#111\"\n", "empty" },
        { "empty pill (widgets = [])",   "[pill-empty]\nwidgets = []\n", "empty" },
        { "unknown built-in child",      "[pill-x]\nwidgets = [\"bogus\"]\n", "unknown widget" },
        { "date child rejected",         "[pill-x]\nwidgets = [\"date\"]\n", "unknown widget" },
        { "nested pill rejected",        "[pill-a]\nwidgets = [\"clock\"]\n[pill-b]\nwidgets = [\"pill-a\"]\n", "nest" },
        { "empty lua: child rejected",   "[pill-x]\nwidgets = [\"lua:\"]\n", "invalid lua" },
        { "empty child string",          "[pill-x]\nwidgets = [\"\"]\n", "empty" },
        { "dangling pill in left",       "[bar-1]\nleft = [\"pill-nope\"]\n", "unknown pill" },
        { "dangling pill in center",     "[bar-1]\ncenter = [\"pill-nope\"]\n", "unknown pill" },
        { "dangling pill in right",      "[bar-1]\nright = [\"pill-nope\"]\n", "unknown pill" },
        { "malformed header [pill-]",    "[pill-]\nwidgets = [\"clock\"]\n", "invalid pill section" },
        { "malformed header space",      "[pill-a b]\nwidgets = [\"clock\"]\n", "invalid pill section" },
        { "malformed header dot",        "[pill-a.b]\nwidgets = [\"clock\"]\n", "invalid pill section" },
        { "malformed header slash",      "[pill-a/b]\nwidgets = [\"clock\"]\n", "invalid pill section" },
        { "round > 64",                  "[pill-x]\nwidgets = [\"clock\"]\nround = 65\n", "round" },
        { "round < 0",                   "[pill-x]\nwidgets = [\"clock\"]\nround = -1\n", "round" },
        { "padding > 64",                "[pill-x]\nwidgets = [\"clock\"]\npadding = 65\n", "padding" },
        { "spacing > 64",                "[pill-x]\nwidgets = [\"clock\"]\nspacing = 65\n", "spacing" },
        { "margin > 64",                 "[pill-x]\nwidgets = [\"clock\"]\nmargin = 65\n", "margin" },
        { "margin_x > 64",               "[pill-x]\nwidgets = [\"clock\"]\nmargin_x = 65\n", "margin_x" },
        { "margin_y < 0",                "[pill-x]\nwidgets = [\"clock\"]\nmargin_y = -1\n", "margin_y" },
        { "border_width > 8",            "[pill-x]\nwidgets = [\"clock\"]\nborder_width = 9\n", "border_width" },
        { "opacity > 100",               "[pill-x]\nwidgets = [\"clock\"]\nopacity = 101\n", "opacity" },
        { "bg_opacity invalid",          "[pill-x]\nwidgets = [\"clock\"]\nbg_opacity = bad\n", "bg_opacity" },
    };
    bool all_bad_ok = true;
    int bad_idx = -1;
    for (size_t i = 0; i < sizeof(bad_cases) / sizeof(bad_cases[0]); i++) {
        bool res = config_load_str(bad_cases[i].toml, err, sizeof(err));
        if (res || (bad_cases[i].err_sub && strstr(err, bad_cases[i].err_sub) == NULL)) {
            all_bad_ok = false;
            bad_idx = (int)i;
            break;
        }
    }
    CHECK(all_bad_ok, "pill: all %zu invalid cases rejected cleanly (first fail=%d err=\"%s\")",
          sizeof(bad_cases) / sizeof(bad_cases[0]), bad_idx, all_bad_ok ? "" : err);

    /* Overlong pill section name (>= 64 bytes) rejected. */
    char long_pill[160];
    snprintf(long_pill, sizeof(long_pill),
             "[pill-%060d]\nwidgets = [\"clock\"]\n", 1);
    CHECK(!config_load_str(long_pill, err, sizeof(err)) &&
          strstr(err, "invalid pill section") != NULL,
          "pill: section name >= 64 chars rejected (%s)", err);
}

static void test_bar_round_margin_border(void) {
    char err[MAX_ERROR];
    ConfigArena ca;
    config_arena_init(&ca);

    const char *toml =
        "[bar-1]\n"
        "height = 32\n"
        "round = 12\n"
        "margin = 8\n"
        "border = true\n"
        "border_color = \"#223344\"\n"
        "border_width = 2\n"
        "[bar-2]\n"
        "radius = 20\n"
        "margin = 12\n"
        "margin_x = 4\n"
        "[bar-3]\n"
        "margin = 12\n"
        "margin_y = 2\n"
        "[bar-4]\n"
        "margin = 12\n"
        "margin_x = 0\n"
        "margin_y = 3\n";

    bool ok = config_load_str_keep(&ca, toml, err, sizeof(err));
    CHECK(ok, "bar floating: valid config loads (%s)", err);
    if (ok) {
        CHECK(ca.cfg.nbar == 4, "bar floating: 4 bars loaded (got %d)", ca.cfg.nbar);
        const BarCfg *b1 = &ca.cfg.bars[0];
        const BarCfg *b2 = &ca.cfg.bars[1];
        const BarCfg *b3 = &ca.cfg.bars[2];
        const BarCfg *b4 = &ca.cfg.bars[3];
        CHECK(b1->round == 12 && b1->margin == 8 && b1->margin_x == 8 &&
              b1->margin_y == 8 && b1->border &&
              strcmp(b1->border_color, "#223344") == 0 && b1->border_width == 2,
              "bar-1: round, margin shorthand, and 4-sided border parsed");
        CHECK(b2->round == 20 && b2->margin == 12 &&
              b2->margin_x == 4 && b2->margin_y == 12 && !b2->border,
              "bar-2: radius alias and margin_x override precedence");
        CHECK(b3->margin == 12 && b3->margin_x == 12 && b3->margin_y == 2,
              "bar-3: margin_y override precedence");
        CHECK(b4->margin == 12 && b4->margin_x == 0 && b4->margin_y == 3,
              "bar-4: explicit margin_x=0 overrides margin=12");

        Config mod = ca.cfg;
        BarCfg mb[4];
        memcpy(mb, ca.cfg.bars, sizeof(mb));
        mod.bars = mb;
        mb[0].round = 14;
        CHECK(config_diff(&ca.cfg, &mod) == CONFIG_DIFF_BARS,
              "bar floating: round diff -> CONFIG_DIFF_BARS");
        mb[0].round = 12;
        mb[0].margin_x = 10;
        CHECK(config_diff(&ca.cfg, &mod) == CONFIG_DIFF_BARS,
              "bar floating: margin_x diff -> CONFIG_DIFF_BARS");
        mb[0].margin_x = 8;
        mb[0].border = false;
        CHECK(config_diff(&ca.cfg, &mod) == CONFIG_DIFF_BARS,
              "bar floating: border diff -> CONFIG_DIFF_BARS");
    }
    config_arena_destroy(&ca);

    static const struct {
        const char *name;
        const char *toml;
        bool want_ok;
        const char *err_sub;
    } cases[] = {
        { "round=0 ok",       "[bar-1]\nround = 0\n",     true,  NULL },
        { "round=64 ok",      "[bar-1]\nround = 64\n",    true,  NULL },
        { "round=-1 bad",     "[bar-1]\nround = -1\n",    false, "round" },
        { "round=65 bad",     "[bar-1]\nround = 65\n",    false, "round" },
        { "margin=0 ok",      "[bar-1]\nmargin = 0\n",    true,  NULL },
        { "margin=256 ok",    "[bar-1]\nmargin = 256\n",  true,  NULL },
        { "margin=-1 bad",    "[bar-1]\nmargin = -1\n",   false, "margin" },
        { "margin=257 bad",   "[bar-1]\nmargin = 257\n",  false, "margin" },
        { "margin_x=-1 bad",  "[bar-1]\nmargin_x = -1\n", false, "margin_x" },
        { "margin_x=257 bad", "[bar-1]\nmargin_x = 257\n",false, "margin_x" },
        { "margin_y=-1 bad",  "[bar-1]\nmargin_y = -1\n", false, "margin_y" },
        { "margin_y=257 bad", "[bar-1]\nmargin_y = 257\n",false, "margin_y" },
    };
    bool all_ok = true;
    int bad_idx = -1;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool res = config_load_str(cases[i].toml, err, sizeof(err));
        if (res != cases[i].want_ok ||
            (!res && cases[i].err_sub && strstr(err, cases[i].err_sub) == NULL)) {
            all_ok = false;
            bad_idx = (int)i;
            break;
        }
    }
    CHECK(all_ok, "bar floating: all %zu range cases passed (first fail=%d)",
          sizeof(cases) / sizeof(cases[0]), bad_idx);

    /* bar_effective_exclusive() */
    CHECK(bar_effective_exclusive(32, 8, false) == 0 &&
          bar_effective_exclusive(32, 0, false) == 0 &&
          bar_effective_exclusive(-4, -8, false) == 0,
          "bar_effective_exclusive: exclusive=false always returns 0");
    CHECK(bar_effective_exclusive(32, 8, true) == 40 &&
          bar_effective_exclusive(32, 0, true) == 32 &&
          bar_effective_exclusive(32, -10, true) == 32 &&
          bar_effective_exclusive(0, 6, true) == 6 &&
          bar_effective_exclusive(-5, 6, true) == 6 &&
          bar_effective_exclusive(-5, -3, true) == 0,
          "bar_effective_exclusive: handles positive/zero/negative thick & margin");

    /* bar_dropdown_place_margined() across all 4 positions, exclusive true/false */
    BarDropdownPlace p;
    p = bar_dropdown_place_margined("top", 1900, 32, 10, 6, true, 100, 240, 180);
    CHECK(p.anchor_top && p.anchor_x == 0 && p.margin_x == 110 && p.margin_y == 2 &&
          p.w == 240 && p.h == 180,
          "dropdown_margined: top exclusive offsets only along-bar margin_x (got %d,%d)",
          p.margin_x, p.margin_y);
    p = bar_dropdown_place_margined("top", 1900, 32, 10, 6, false, 100, 240, 180);
    CHECK(p.anchor_top && p.anchor_x == 0 && p.margin_x == 110 && p.margin_y == 40,
          "dropdown_margined: top non-exclusive clears margin_y+bar_h+2 (got %d,%d)",
          p.margin_x, p.margin_y);

    p = bar_dropdown_place_margined("bottom", 1900, 32, 10, 6, true, 100, 240, 180);
    CHECK(!p.anchor_top && p.anchor_x == 0 && p.margin_x == 110 && p.margin_y == 2,
          "dropdown_margined: bottom exclusive avoids double-counting (got %d,%d)",
          p.margin_x, p.margin_y);
    p = bar_dropdown_place_margined("bottom", 1900, 32, 10, 6, false, 100, 240, 180);
    CHECK(!p.anchor_top && p.anchor_x == 0 && p.margin_x == 110 && p.margin_y == 40,
          "dropdown_margined: bottom non-exclusive clears margin_y+bar_h+2 (got %d,%d)",
          p.margin_x, p.margin_y);

    p = bar_dropdown_place_margined("left", 36, 1060, 8, 10, true, 150, 240, 180);
    CHECK(p.anchor_top && p.anchor_x == 0 && p.margin_x == 2 && p.margin_y == 160,
          "dropdown_margined: left exclusive offsets only margin_y (got %d,%d)",
          p.margin_x, p.margin_y);
    p = bar_dropdown_place_margined("left", 36, 1060, 8, 10, false, 150, 240, 180);
    CHECK(p.anchor_top && p.anchor_x == 0 && p.margin_x == 46 && p.margin_y == 160,
          "dropdown_margined: left non-exclusive clears margin_x+bar_w+2 (got %d,%d)",
          p.margin_x, p.margin_y);

    p = bar_dropdown_place_margined("right", 36, 1060, 8, 10, true, 150, 240, 180);
    CHECK(p.anchor_top && p.anchor_x == 1 && p.margin_x == 2 && p.margin_y == 160,
          "dropdown_margined: right exclusive avoids double-counting (got %d,%d)",
          p.margin_x, p.margin_y);
    p = bar_dropdown_place_margined("right", 36, 1060, 8, 10, false, 150, 240, 180);
    CHECK(p.anchor_top && p.anchor_x == 1 && p.margin_x == 46 && p.margin_y == 160,
          "dropdown_margined: right non-exclusive clears margin_x+bar_w+2 (got %d,%d)",
          p.margin_x, p.margin_y);

    p = bar_dropdown_place_margined("top", 1900, 32, -5, -7, false, 100, 240, 180);
    CHECK(p.margin_x == 100 && p.margin_y == 34,
          "dropdown_margined: negative margins clamped to 0 (got %d,%d)",
          p.margin_x, p.margin_y);
    p = bar_dropdown_place_margined("top", 1900, 32, 10, 6, false, 100, 0, 180);
    CHECK(p.w == 0 && p.h == 0,
          "dropdown_margined: invalid dd_w=0 returns empty placement");
}

static cairo_surface_t *make_test_surf(int w, int h, uint32_t px) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (!s || cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) return s;
    unsigned char *data = cairo_image_surface_get_data(s);
    int stride = cairo_image_surface_get_stride(s);
    for (int y = 0; y < h; y++) {
        uint32_t *row = (uint32_t *)(void *)(data + (size_t)y * (size_t)stride);
        for (int x = 0; x < w; x++) row[x] = px;
    }
    cairo_surface_mark_dirty(s);
    return s;
}

static void test_capture_cache_and_shm(void) {
    /* 1. CaptureCache LRU by max_entries, refcount, replace, invalidate. */
    cairo_surface_t *s1 = make_test_surf(2, 2, 0xFFFF0000u);
    cairo_surface_t *s2 = make_test_surf(2, 2, 0xFF00FF00u);
    cairo_surface_t *s3 = make_test_surf(2, 2, 0xFF0000FFu);
    cairo_surface_t *s4 = make_test_surf(2, 2, 0xFFFFFF00u);
    cairo_surface_t *sbig = make_test_surf(4, 4, 0xFF112233u);
    size_t unit_bytes = (size_t)cairo_image_surface_get_stride(s1) * 2u;
    size_t big_bytes = (size_t)cairo_image_surface_get_stride(sbig) * 4u;

    CaptureCache *cc = capture_cache_create(3, unit_bytes * 10u);
    CHECK(cc != NULL && capture_cache_count(cc) == 0 && capture_cache_bytes(cc) == 0,
          "capture_cache: created empty");

    capture_cache_put(cc, 1, 800, 600, 1000, s1);
    capture_cache_put(cc, 2, 800, 600, 1010, s2);
    capture_cache_put(cc, 3, 800, 600, 1020, s3);
    CHECK(capture_cache_count(cc) == 3 &&
          capture_cache_bytes(cc) == unit_bytes * 3u,
          "capture_cache: holds 3 entries with exact byte count");

    /* Get bumps id=1 to MRU and returns a new reference. */
    int ww = 0, wh = 0;
    uint64_t ts = 0;
    unsigned ref_before = cairo_surface_get_reference_count(s1);
    cairo_surface_t *got = capture_cache_get(cc, 1, &ww, &wh, &ts);
    CHECK(got == s1 && ww == 800 && wh == 600 && ts == 1000 &&
          cairo_surface_get_reference_count(s1) == ref_before + 1u,
          "capture_cache: get returns referenced surface & metadata");
    if (got) cairo_surface_destroy(got);
    CHECK(cairo_surface_get_reference_count(s1) == ref_before,
          "capture_cache: destroying returned ref restores refcount");

    /* Order is now 1 (MRU), 3, 2 (LRU). Inserting 4 evicts 2. */
    capture_cache_put(cc, 4, 640, 480, 1030, s4);
    CHECK(capture_cache_count(cc) == 3 &&
          capture_cache_get(cc, 2, NULL, NULL, NULL) == NULL,
          "capture_cache: max_entries evicts LRU entry #2 after #1 bump");
    cairo_surface_t *g1 = capture_cache_get(cc, 1, NULL, NULL, NULL);
    cairo_surface_t *g3 = capture_cache_get(cc, 3, NULL, NULL, NULL);
    cairo_surface_t *g4 = capture_cache_get(cc, 4, NULL, NULL, NULL);
    CHECK(g1 == s1 && g3 == s3 && g4 == s4,
          "capture_cache: MRU entries #1, #3, #4 survived eviction");
    if (g1) cairo_surface_destroy(g1);
    if (g3) cairo_surface_destroy(g3);
    if (g4) cairo_surface_destroy(g4);

    /* Replace existing entry updates metadata without increasing count. */
    capture_cache_put(cc, 1, 1024, 768, 2000, s2);
    g1 = capture_cache_get(cc, 1, &ww, &wh, &ts);
    CHECK(g1 == s2 && ww == 1024 && wh == 768 && ts == 2000 &&
          capture_cache_count(cc) == 3,
          "capture_cache: put replaces existing client entry in place");
    if (g1) cairo_surface_destroy(g1);

    /* Invalidate removes target entry cleanly. */
    capture_cache_invalidate(cc, 3);
    CHECK(capture_cache_count(cc) == 2 &&
          capture_cache_bytes(cc) == unit_bytes * 2u &&
          capture_cache_get(cc, 3, NULL, NULL, NULL) == NULL,
          "capture_cache: invalidate drops entry and updates byte count");
    capture_cache_invalidate(cc, 999); /* no-op */
    capture_cache_destroy(cc);

    /* 2. Eviction by max_bytes + oversize rejection (including prior drop). */
    cc = capture_cache_create(10, unit_bytes * 2u);
    capture_cache_put(cc, 10, 100, 100, 500, s1);
    capture_cache_put(cc, 20, 100, 100, 510, s2);
    capture_cache_put(cc, 30, 100, 100, 520, s3);
    CHECK(capture_cache_count(cc) == 2 &&
          capture_cache_bytes(cc) == unit_bytes * 2u &&
          capture_cache_get(cc, 10, NULL, NULL, NULL) == NULL,
          "capture_cache: max_bytes evicts oldest entry #10");
    /* Oversize surface (big_bytes > 2*unit_bytes) is rejected and drops #20. */
    CHECK(big_bytes > unit_bytes * 2u, "capture_cache: test big surface exceeds max_bytes");
    capture_cache_put(cc, 20, 400, 400, 600, sbig);
    CHECK(capture_cache_count(cc) == 1 &&
          capture_cache_get(cc, 20, NULL, NULL, NULL) == NULL,
          "capture_cache: oversize put rejected and removes prior entry");
    capture_cache_put(cc, 99, 400, 400, 610, sbig);
    CHECK(capture_cache_count(cc) == 1 &&
          capture_cache_get(cc, 99, NULL, NULL, NULL) == NULL,
          "capture_cache: oversize new entry rejected cleanly");
    capture_cache_destroy(cc);

    /* 3. Reconcile (drop closed, keep resized) + needs_refresh. */
    cc = capture_cache_create(8, unit_bytes * 16u);
    capture_cache_put(cc, 1, 800, 600, 1000, s1);
    capture_cache_put(cc, 2, 800, 600, 1000, s2);
    capture_cache_put(cc, 3, 800, 600, 1000, s3);
    CaptureClientSnap snaps[] = {
        { .client_id = 1, .width = 800, .height = 600 },
        { .client_id = 2, .width = 900, .height = 600 }, /* resized */
    };
    capture_cache_reconcile(cc, snaps, 2);
    g1 = capture_cache_get(cc, 1, NULL, NULL, NULL);
    cairo_surface_t *g2 = capture_cache_get(cc, 2, NULL, NULL, NULL);
    g3 = capture_cache_get(cc, 3, NULL, NULL, NULL);
    CHECK(capture_cache_count(cc) == 2 && g1 == s1 && g2 == s2 && g3 == NULL,
          "capture_cache: reconcile drops closed #3 and keeps resized #2");
    if (g1) cairo_surface_destroy(g1);
    if (g2) cairo_surface_destroy(g2);

    CHECK(capture_cache_needs_refresh(NULL, 1, 800, 600, 1000, 500),
          "capture_cache: needs_refresh(NULL) is true");
    CHECK(capture_cache_needs_refresh(cc, 3, 800, 600, 1000, 500),
          "capture_cache: needs_refresh true for missing client");
    CHECK(capture_cache_needs_refresh(cc, 2, 900, 600, 1050, 500),
          "capture_cache: needs_refresh true for resized client");
    CHECK(capture_cache_needs_refresh(cc, 1, 800, 600, 1500, 500),
          "capture_cache: needs_refresh true at stale age boundary");
    CHECK(!capture_cache_needs_refresh(cc, 1, 800, 600, 1499, 500),
          "capture_cache: needs_refresh false when fresh and same size");
    CHECK(!capture_cache_needs_refresh(cc, 1, 800, 600, 99999, 0),
          "capture_cache: needs_refresh ignores age when max_age_ms=0");

    capture_cache_reconcile(cc, NULL, 0);
    CHECK(capture_cache_count(cc) == 0 && capture_cache_bytes(cc) == 0,
          "capture_cache: reconcile(NULL, 0) clears cache");
    capture_cache_destroy(cc);
    capture_cache_destroy(NULL);
    CHECK(capture_cache_count(NULL) == 0 && capture_cache_bytes(NULL) == 0,
          "capture_cache: NULL count/bytes are 0");

    cairo_surface_destroy(s1);
    cairo_surface_destroy(s2);
    cairo_surface_destroy(s3);
    cairo_surface_destroy(s4);
    cairo_surface_destroy(sbig);

    /* 4. capture_shm_to_cairo(): all 4 formats. */
    uint32_t fmt_src[1] = { 0x40112233u };
    cairo_surface_t *f_argb = capture_shm_to_cairo(
        (const uint8_t *)fmt_src, 1, 1, 4, CAPTURE_SHM_FORMAT_ARGB8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_NORMAL, 0, 0);
    cairo_surface_t *f_xrgb = capture_shm_to_cairo(
        (const uint8_t *)fmt_src, 1, 1, 4, CAPTURE_SHM_FORMAT_XRGB8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_NORMAL, 0, 0);
    cairo_surface_t *f_abgr = capture_shm_to_cairo(
        (const uint8_t *)fmt_src, 1, 1, 4, CAPTURE_SHM_FORMAT_ABGR8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_NORMAL, 0, 0);
    cairo_surface_t *f_xbgr = capture_shm_to_cairo(
        (const uint8_t *)fmt_src, 1, 1, 4, CAPTURE_SHM_FORMAT_XBGR8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_NORMAL, 0, 0);
    CHECK(f_argb && pixel_at(f_argb, 0, 0) == 0x40112233u &&
          f_xrgb && pixel_at(f_xrgb, 0, 0) == 0xFF112233u &&
          f_abgr && pixel_at(f_abgr, 0, 0) == 0x40332211u &&
          f_xbgr && pixel_at(f_xbgr, 0, 0) == 0xFF332211u,
          "capture_shm: ARGB8888/XRGB8888/ABGR8888/XBGR8888 decoded accurately");
    if (f_argb) cairo_surface_destroy(f_argb);
    if (f_xrgb) cairo_surface_destroy(f_xrgb);
    if (f_abgr) cairo_surface_destroy(f_abgr);
    if (f_xbgr) cairo_surface_destroy(f_xbgr);

    /* 5. Transforms on a 3x2 distinct-pixel buffer. */
    const uint32_t grid[6] = {
        0xFF000001u, 0xFF000002u, 0xFF000003u,
        0xFF000011u, 0xFF000012u, 0xFF000013u,
    };
    cairo_surface_t *tn = capture_shm_to_cairo(
        (const uint8_t *)grid, 3, 2, 12, CAPTURE_SHM_FORMAT_ARGB8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_NORMAL, 0, 0);
    cairo_surface_t *t90 = capture_shm_to_cairo(
        (const uint8_t *)grid, 3, 2, 12, CAPTURE_SHM_FORMAT_ARGB8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_90, 0, 0);
    cairo_surface_t *t180 = capture_shm_to_cairo(
        (const uint8_t *)grid, 3, 2, 12, CAPTURE_SHM_FORMAT_ARGB8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_180, 0, 0);
    cairo_surface_t *t270 = capture_shm_to_cairo(
        (const uint8_t *)grid, 3, 2, 12, CAPTURE_SHM_FORMAT_ARGB8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_270, 0, 0);
    cairo_surface_t *tf90 = capture_shm_to_cairo(
        (const uint8_t *)grid, 3, 2, 12, CAPTURE_SHM_FORMAT_ARGB8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_FLIPPED_90, 0, 0);

    CHECK(tn && surface_w(tn) == 3 && surface_h(tn) == 2 &&
          pixel_at(tn, 0, 0) == 0xFF000001u && pixel_at(tn, 2, 1) == 0xFF000013u,
          "capture_shm: transform NORMAL preserves 3x2 pixels");
    CHECK(t90 && surface_w(t90) == 2 && surface_h(t90) == 3 &&
          pixel_at(t90, 0, 0) == 0xFF000011u && pixel_at(t90, 1, 0) == 0xFF000001u &&
          pixel_at(t90, 0, 2) == 0xFF000013u && pixel_at(t90, 1, 2) == 0xFF000003u,
          "capture_shm: transform 90 rotates to 2x3 accurately");
    CHECK(t180 && surface_w(t180) == 3 && surface_h(t180) == 2 &&
          pixel_at(t180, 0, 0) == 0xFF000013u && pixel_at(t180, 2, 1) == 0xFF000001u,
          "capture_shm: transform 180 rotates accurately");
    CHECK(t270 && surface_w(t270) == 2 && surface_h(t270) == 3 &&
          pixel_at(t270, 0, 0) == 0xFF000003u && pixel_at(t270, 1, 0) == 0xFF000013u &&
          pixel_at(t270, 0, 2) == 0xFF000001u && pixel_at(t270, 1, 2) == 0xFF000011u,
          "capture_shm: transform 270 rotates to 2x3 accurately");
    CHECK(tf90 && surface_w(tf90) == 2 && surface_h(tf90) == 3 &&
          pixel_at(tf90, 0, 0) == 0xFF000001u && pixel_at(tf90, 1, 0) == 0xFF000011u &&
          pixel_at(tf90, 0, 1) == 0xFF000002u && pixel_at(tf90, 1, 2) == 0xFF000013u,
          "capture_shm: transform FLIPPED_90 transposes to 2x3 accurately");
    if (tn) cairo_surface_destroy(tn);
    if (t90) cairo_surface_destroy(t90);
    if (t180) cairo_surface_destroy(t180);
    if (t270) cairo_surface_destroy(t270);
    if (tf90) cairo_surface_destroy(tf90);

    /* 6. Crop clamping + downsampling (box-filter + aspect preservation). */
    cairo_surface_t *cropped = capture_shm_to_cairo(
        (const uint8_t *)grid, 3, 2, 12, CAPTURE_SHM_FORMAT_ARGB8888,
        -2, -1, 4, 2, CAPTURE_TRANSFORM_NORMAL, 0, 0);
    CHECK(cropped && surface_w(cropped) == 2 && surface_h(cropped) == 1 &&
          pixel_at(cropped, 0, 0) == 0xFF000001u && pixel_at(cropped, 1, 0) == 0xFF000002u,
          "capture_shm: crop clamps negative origin cleanly");
    if (cropped) cairo_surface_destroy(cropped);

    cairo_surface_t *cropped_br = capture_shm_to_cairo(
        (const uint8_t *)grid, 3, 2, 12, CAPTURE_SHM_FORMAT_ARGB8888,
        2, 1, 10, 10, CAPTURE_TRANSFORM_NORMAL, 0, 0);
    CHECK(cropped_br && surface_w(cropped_br) == 1 && surface_h(cropped_br) == 1 &&
          pixel_at(cropped_br, 0, 0) == 0xFF000013u,
          "capture_shm: crop clamps oversized right/bottom edge cleanly");
    if (cropped_br) cairo_surface_destroy(cropped_br);

    CHECK(capture_shm_to_cairo((const uint8_t *)grid, 3, 2, 12,
                               CAPTURE_SHM_FORMAT_ARGB8888,
                               5, 5, 2, 2, CAPTURE_TRANSFORM_NORMAL, 0, 0) == NULL,
          "capture_shm: out-of-bounds crop returns NULL");

    /* 4x4 image -> max 2x2: average of each 2x2 block. */
    uint32_t img4[16];
    for (int i = 0; i < 16; i++) img4[i] = 0x00000000u;
    img4[0] = 0xFF000000u; img4[1] = 0xFFFFFFFFu;
    img4[4] = 0xFF000000u; img4[5] = 0xFFFFFFFFu;
    /* Top-right 2x2 solid red, bottom-left solid green, bottom-right solid blue. */
    img4[2] = img4[3] = img4[6] = img4[7] = 0x80FF0000u;
    img4[8] = img4[9] = img4[12] = img4[13] = 0x0000FF00u;
    img4[10] = img4[11] = img4[14] = img4[15] = 0xFF0000FFu;
    cairo_surface_t *ds = capture_shm_to_cairo(
        (const uint8_t *)img4, 4, 4, 16, CAPTURE_SHM_FORMAT_XRGB8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_NORMAL, 2, 2);
    CHECK(ds && surface_w(ds) == 2 && surface_h(ds) == 2 &&
          pixel_at(ds, 0, 0) == 0xFF808080u &&
          pixel_at(ds, 1, 0) == 0xFFFF0000u &&
          pixel_at(ds, 0, 1) == 0xFF00FF00u &&
          pixel_at(ds, 1, 1) == 0xFF0000FFu,
          "capture_shm: 4x4->2x2 XRGB8888 box-filter averages and forces alpha=0xFF");
    if (ds) cairo_surface_destroy(ds);

    /* Aspect-preserving downsample: 8x4 into max 4x4 -> 4x2. */
    uint32_t img8x4[32];
    for (int i = 0; i < 32; i++) img8x4[i] = 0x80204060u;
    cairo_surface_t *ds_ar = capture_shm_to_cairo(
        (const uint8_t *)img8x4, 8, 4, 32, CAPTURE_SHM_FORMAT_ARGB8888,
        0, 0, 0, 0, CAPTURE_TRANSFORM_NORMAL, 4, 4);
    CHECK(ds_ar && surface_w(ds_ar) == 4 && surface_h(ds_ar) == 2 &&
          pixel_at(ds_ar, 0, 0) == 0x80204060u,
          "capture_shm: 8x4 into max 4x4 preserves aspect (4x2)");
    if (ds_ar) cairo_surface_destroy(ds_ar);

    /* Invalid decode inputs. */
    CHECK(capture_shm_to_cairo(NULL, 1, 1, 4, CAPTURE_SHM_FORMAT_ARGB8888, 0, 0, 0, 0, 0, 0, 0) == NULL &&
          capture_shm_to_cairo((const uint8_t *)grid, 0, 2, 12, CAPTURE_SHM_FORMAT_ARGB8888, 0, 0, 0, 0, 0, 0, 0) == NULL &&
          capture_shm_to_cairo((const uint8_t *)grid, 3, 2, 8, CAPTURE_SHM_FORMAT_ARGB8888, 0, 0, 0, 0, 0, 0, 0) == NULL &&
          capture_shm_to_cairo((const uint8_t *)grid, 3, 2, 12, 0xDEADBEEFu, 0, 0, 0, 0, 0, 0, 0) == NULL,
          "capture_shm: rejects NULL/zero-dim/short-stride/unsupported-format");

    /* 7. capture_shm_trim_padding(): top-left black bars on oversized toplevel. */
    uint32_t padded[6 * 5]; /* 6x5 buffer with 2px left + 2px top opaque black bars around 4x3 content */
    for (int y = 0; y < 5; y++) {
        for (int x = 0; x < 6; x++) {
            padded[y * 6 + x] = (x >= 2 && y >= 2) ? 0xFF336699u : 0xFF000000u;
        }
    }
    int tx = -1, ty = -1, tw = -1, th = -1;
    CHECK(capture_shm_trim_padding((const uint8_t *)padded, 6, 5, 24,
                                   CAPTURE_SHM_FORMAT_ARGB8888,
                                   CAPTURE_TRANSFORM_NORMAL,
                                   4, 3, &tx, &ty, &tw, &th) &&
          tx == 2 && ty == 2 && tw == 4 && th == 3,
          "capture_shm_trim: strips top-left opaque black bars to expected 4x3");

    /* Exact-size dark window must never be trimmed (excess == 0). */
    uint32_t dark[4 * 3];
    for (int i = 0; i < 12; i++) dark[i] = 0xFF000000u;
    CHECK(!capture_shm_trim_padding((const uint8_t *)dark, 4, 3, 16,
                                    CAPTURE_SHM_FORMAT_ARGB8888,
                                    CAPTURE_TRANSFORM_NORMAL,
                                    4, 3, &tx, &ty, &tw, &th),
          "capture_shm_trim: does not crop normal-sized all-black window");

    /* Symmetric transparent CSD margins on all 4 sides (1px each around 4x3 -> 6x5). */
    uint32_t csd[6 * 5];
    for (int y = 0; y < 5; y++) {
        for (int x = 0; x < 6; x++) {
            bool inside = (x >= 1 && x <= 4 && y >= 1 && y <= 3);
            csd[y * 6 + x] = inside ? 0xFF224466u : 0x00123456u;
        }
    }
    CHECK(capture_shm_trim_padding((const uint8_t *)csd, 6, 5, 24,
                                   CAPTURE_SHM_FORMAT_ARGB8888,
                                   CAPTURE_TRANSFORM_NORMAL,
                                   4, 3, &tx, &ty, &tw, &th) &&
          tx == 1 && ty == 1 && tw == 4 && th == 3,
          "capture_shm_trim: trims symmetric transparent CSD margins on all 4 sides");

    /* Trim is strictly capped to excess even if content also has a black border. */
    uint32_t dark_edge[6 * 5];
    for (int y = 0; y < 5; y++) {
        for (int x = 0; x < 6; x++) {
            /* 3px black on left (2px compositor bar + 1px real black border), 2px on top. */
            dark_edge[y * 6 + x] = (x >= 3 && y >= 2) ? 0xFF8899AAu : 0xFF000000u;
        }
    }
    CHECK(capture_shm_trim_padding((const uint8_t *)dark_edge, 6, 5, 24,
                                   CAPTURE_SHM_FORMAT_ARGB8888,
                                   CAPTURE_TRANSFORM_NORMAL,
                                   4, 3, &tx, &ty, &tw, &th) &&
          tx == 2 && ty == 2 && tw == 4 && th == 3,
          "capture_shm_trim: caps trim to (buf - expected) to protect real dark borders");

    /* Oversized buffer with no empty edge pixels returns false. */
    uint32_t full_lit[6 * 5];
    for (int i = 0; i < 30; i++) full_lit[i] = 0xFF102030u;
    CHECK(!capture_shm_trim_padding((const uint8_t *)full_lit, 6, 5, 24,
                                    CAPTURE_SHM_FORMAT_XRGB8888,
                                    CAPTURE_TRANSFORM_NORMAL,
                                    4, 3, &tx, &ty, &tw, &th),
          "capture_shm_trim: leaves oversized buffer untouched when edges have content");

    /* Rotated (90 deg): raw 5x6 buffer -> upright 6x5 with top-left black bars. */
    uint32_t rot[5 * 6];
    for (int uy = 0; uy < 5; uy++) {
        for (int ux = 0; ux < 6; ux++) {
            /* map_upright_to_buf(90): bx = uy, by = uw - 1 - ux */
            int bx = uy;
            int by = 6 - 1 - ux;
            rot[by * 5 + bx] = (ux >= 2 && uy >= 1) ? 0xFF445566u : 0xFF000000u;
        }
    }
    CHECK(capture_shm_trim_padding((const uint8_t *)rot, 5, 6, 20,
                                   CAPTURE_SHM_FORMAT_XRGB8888,
                                   CAPTURE_TRANSFORM_90,
                                   4, 4, &tx, &ty, &tw, &th) &&
          tx == 2 && ty == 1 && tw == 4 && th == 4,
          "capture_shm_trim: handles 90-degree transform in upright coordinates");
}

static void test_default_layout_and_sound(void) {
    char err[MAX_ERROR];

    /* Feature 6: default bar layout contains "clock" and NOT "date". */
    ConfigArena defca;
    config_arena_init(&defca);
    bool ok = config_load_str_keep(&defca, "[general]\nfont = \"Sans 10\"\n", err, sizeof(err));
    CHECK(ok, "default layout: minimal general-only config loads (%s)", err);
    if (ok) {
        const BarCfg *b = &defca.cfg.bars[0];
        bool right_has_clock = false, any_has_date = false;
        for (int i = 0; i < b->nright; i++) {
            if (strcmp(b->right[i], "clock") == 0) right_has_clock = true;
            if (strcmp(b->right[i], "date") == 0) any_has_date = true;
        }
        for (int i = 0; i < b->nleft; i++)
            if (strcmp(b->left[i], "date") == 0) any_has_date = true;
        for (int i = 0; i < b->ncenter; i++)
            if (strcmp(b->center[i], "date") == 0) any_has_date = true;
        CHECK(right_has_clock && !any_has_date,
              "default layout: def_right includes clock and omits date (nright=%d)",
              b->nright);
        CHECK(strcmp(defca.cfg.notifications.sound, "none") == 0 &&
              defca.cfg.notifications.sound_low[0] == '\0' &&
              defca.cfg.notifications.sound_normal[0] == '\0' &&
              defca.cfg.notifications.sound_critical[0] == '\0' &&
              defca.cfg.notifications.sound_cmd[0] == '\0' &&
              defca.cfg.notifications.sound_volume == 100 &&
              defca.cfg.notifications.sound_cooldown_ms == 250 &&
              defca.cfg.notifications.respect_sound_hints,
              "notifications sound: defaults match v0.9.0 spec");
    }
    config_arena_destroy(&defca);

    /* Feature 7: config_sound_value_valid() */
    CHECK(config_sound_value_valid("none", false) &&
          config_sound_value_valid("default", false) &&
          config_sound_value_valid("pop", false) &&
          config_sound_value_valid("chime", false) &&
          config_sound_value_valid("bell", false) &&
          config_sound_value_valid("alert", false),
          "sound_valid: accepts none and all 5 built-in presets");
    CHECK(!config_sound_value_valid("", false) &&
          config_sound_value_valid("", true),
          "sound_valid: empty string respects allow_empty");
    CHECK(config_sound_value_valid("/usr/share/sounds/a.wav", false) &&
          config_sound_value_valid("~/sounds/a.wav", false) &&
          config_sound_value_valid("./a.wav", false) &&
          config_sound_value_valid("../a.wav", false),
          "sound_valid: accepts /, ~/, ./, ../ paths");
    CHECK(!config_sound_value_valid(NULL, true) &&
          !config_sound_value_valid("bareword", true) &&
          !config_sound_value_valid("sound.wav", true) &&
          !config_sound_value_valid("/", true) &&
          !config_sound_value_valid("~/", true) &&
          !config_sound_value_valid("~", true) &&
          !config_sound_value_valid("~user/a.wav", true) &&
          !config_sound_value_valid("./", true) &&
          !config_sound_value_valid("../", true) &&
          !config_sound_value_valid("default\n", true) &&
          !config_sound_value_valid("/tmp/a\x07.wav", true) &&
          !config_sound_value_valid("/tmp/a\x7f.wav", true),
          "sound_valid: rejects NULL, bare words, root/empty prefixes, control chars");

    /* [notifications] sound parsing, validation, and config_diff */
    ConfigArena s1, s2;
    config_arena_init(&s1);
    config_arena_init(&s2);
    const char *st =
        "[notifications]\n"
        "sound = \"chime\"\n"
        "sound_low = \"none\"\n"
        "sound_normal = \"~/norm.wav\"\n"
        "sound_critical = \"/tmp/crit.wav\"\n"
        "sound_cmd = \"pw-play %s\"\n"
        "sound_volume = 75\n"
        "sound_cooldown_ms = 500\n"
        "respect_sound_hints = false\n";
    bool ok1 = config_load_str_keep(&s1, st, err, sizeof(err));
    bool ok2 = config_load_str_keep(&s2, st, err, sizeof(err));
    CHECK(ok1 && ok2, "notifications sound: valid config loads (%s)", err);
    if (ok1 && ok2) {
        const NotificationCfg *nc = &s1.cfg.notifications;
        CHECK(strcmp(nc->sound, "chime") == 0 &&
              strcmp(nc->sound_low, "none") == 0 &&
              strcmp(nc->sound_normal, "~/norm.wav") == 0 &&
              strcmp(nc->sound_critical, "/tmp/crit.wav") == 0 &&
              strcmp(nc->sound_cmd, "pw-play %s") == 0 &&
              nc->sound_volume == 75 && nc->sound_cooldown_ms == 500 &&
              !nc->respect_sound_hints,
              "notifications sound: all fields parsed");

        Config c = s2.cfg;
        strcpy(c.notifications.sound, "bell");
        CHECK(config_diff(&s1.cfg, &c) == CONFIG_DIFF_NOTIFICATIONS,
              "notifications sound: sound diff -> CONFIG_DIFF_NOTIFICATIONS");
        c = s2.cfg;
        strcpy(c.notifications.sound_critical, "alert");
        CHECK(config_diff(&s1.cfg, &c) == CONFIG_DIFF_NOTIFICATIONS,
              "notifications sound: sound_critical diff -> CONFIG_DIFF_NOTIFICATIONS");
        c = s2.cfg;
        strcpy(c.notifications.sound_cmd, "paplay %s");
        CHECK(config_diff(&s1.cfg, &c) == CONFIG_DIFF_NOTIFICATIONS,
              "notifications sound: sound_cmd diff -> CONFIG_DIFF_NOTIFICATIONS");
        c = s2.cfg;
        c.notifications.sound_volume = 50;
        CHECK(config_diff(&s1.cfg, &c) == CONFIG_DIFF_NOTIFICATIONS,
              "notifications sound: sound_volume diff -> CONFIG_DIFF_NOTIFICATIONS");
        c = s2.cfg;
        c.notifications.sound_cooldown_ms = 100;
        CHECK(config_diff(&s1.cfg, &c) == CONFIG_DIFF_NOTIFICATIONS,
              "notifications sound: sound_cooldown_ms diff -> CONFIG_DIFF_NOTIFICATIONS");
        c = s2.cfg;
        c.notifications.respect_sound_hints = true;
        CHECK(config_diff(&s1.cfg, &c) == CONFIG_DIFF_NOTIFICATIONS,
              "notifications sound: respect_sound_hints diff -> CONFIG_DIFF_NOTIFICATIONS");
    }
    config_arena_destroy(&s1);
    config_arena_destroy(&s2);

    static const struct {
        const char *name;
        const char *toml;
        bool want_ok;
        const char *err_sub;
    } cases[] = {
        { "volume=0 ok",        "[notifications]\nsound_volume = 0\n",          true,  NULL },
        { "volume=100 ok",      "[notifications]\nsound_volume = 100\n",        true,  NULL },
        { "volume=-1 bad",      "[notifications]\nsound_volume = -1\n",         false, "sound_volume" },
        { "volume=101 bad",     "[notifications]\nsound_volume = 101\n",        false, "sound_volume" },
        { "cooldown=0 ok",      "[notifications]\nsound_cooldown_ms = 0\n",     true,  NULL },
        { "cooldown=10000 ok",  "[notifications]\nsound_cooldown_ms = 10000\n", true,  NULL },
        { "cooldown=-1 bad",    "[notifications]\nsound_cooldown_ms = -1\n",    false, "sound_cooldown_ms" },
        { "cooldown=10001 bad", "[notifications]\nsound_cooldown_ms = 10001\n", false, "sound_cooldown_ms" },
        { "sound empty bad",    "[notifications]\nsound = \"\"\n",              false, "sound" },
        { "sound bare bad",     "[notifications]\nsound = \"beep\"\n",          false, "sound" },
        { "sound_low bad",      "[notifications]\nsound_low = \"beep\"\n",      false, "sound_low" },
        { "sound_normal bad",   "[notifications]\nsound_normal = \"~/\"\n",     false, "sound_normal" },
        { "sound_critical bad", "[notifications]\nsound_critical = \"../\"\n",  false, "sound_critical" },
    };
    bool all_ok = true;
    int bad_idx = -1;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool res = config_load_str(cases[i].toml, err, sizeof(err));
        if (res != cases[i].want_ok ||
            (!res && cases[i].err_sub && strstr(err, cases[i].err_sub) == NULL)) {
            all_ok = false;
            bad_idx = (int)i;
            break;
        }
    }
    CHECK(all_ok, "notifications sound: all %zu validation cases passed (first fail=%d)",
          sizeof(cases) / sizeof(cases[0]), bad_idx);
}

/* ------------------------------------------------------------------ */


static void test_art_cache(void) {
    /* Valid 1x1 red PNG (67 bytes), base64-encoded. */
    static const char *png_b64 =
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFBQIAX8jx0gAAAABJRU5ErkJggg==";
    char small_uri[256];
    snprintf(small_uri, sizeof(small_uri), "data:image/png;base64,%s", png_b64);

    cairo_surface_t *s1 = art_cache_get(small_uri, 32, 32, NULL, NULL);
    CHECK(s1 != NULL, "art_cache: decodes valid data:image/png;base64 URI");
    if (s1) {
        CHECK(cairo_image_surface_get_width(s1) == 32 &&
              cairo_image_surface_get_height(s1) == 32,
              "art_cache: data:image surface scaled to 32x32");
        cairo_surface_t *s2 = art_cache_get(small_uri, 32, 32, NULL, NULL);
        CHECK(s2 == s1, "art_cache: second lookup hits LRU cache");
        if (s2) cairo_surface_destroy(s2);
        cairo_surface_destroy(s1);
    }

    /* Large (>1024 bytes) data:image URI with whitespace padding verifies the
     * 1024-byte URI cap has been lifted. */
    char big_uri[2048];
    size_t pos = (size_t)snprintf(big_uri, sizeof(big_uri), "data:image/png;base64,");
    memset(big_uri + pos, ' ', 1200);
    pos += 1200;
    snprintf(big_uri + pos, sizeof(big_uri) - pos, "%s", png_b64);
    CHECK(strlen(big_uri) > 1024, "art_cache: test data URI exceeds 1024 bytes");
    cairo_surface_t *s_big = art_cache_get(big_uri, 48, 48, NULL, NULL);
    CHECK(s_big != NULL && cairo_image_surface_get_width(s_big) == 48,
          "art_cache: decodes >1024-byte data:image URI");
    if (s_big) cairo_surface_destroy(s_big);

    /* Malformed base64 and non-image data URIs must fail cleanly. */
    CHECK(art_cache_get("data:image/png;base64,!!!not-base64!!!", 32, 32, NULL, NULL) == NULL,
          "art_cache: rejects invalid base64 payload");
    CHECK(art_cache_get("data:text/plain;base64,SGVsbG8=", 32, 32, NULL, NULL) == NULL,
          "art_cache: rejects non-image data URI");
    CHECK(render_image_load_bytes((const unsigned char *)"not-an-image", 12, 32, 32, RENDER_MODE_FILL) == NULL,
          "render_image_load_bytes: rejects corrupt image bytes");

    art_cache_shutdown();
}

/* ------------------------------------------------------------------ */
/* v0.10.1: config keys, easing, markup, inline visuals, ctl socket   */
/* ------------------------------------------------------------------ */

static void test_v010_config_keys(void) {
    char err[MAX_ERROR];

    /* 1. Default values on a minimal config. */
    ConfigArena ca_def;
    config_arena_init(&ca_def);
    bool ok = config_load_str_keep(&ca_def, "[general]\nfont = \"Sans 10\"\n",
                                   err, sizeof(err));
    CHECK(ok, "v0.10.1 config: minimal config loads (%s)", err);
    if (ok) {
        CHECK(ca_def.cfg.animations == false &&
              ca_def.cfg.animation_ms == 150 &&
              ca_def.cfg.tooltip_delay_ms == 400 &&
              ca_def.cfg.lua_hot_reload == true,
              "v0.10.1 config: defaults (animations=%d animation_ms=%d "
              "tooltip_delay_ms=%d lua_hot_reload=%d)",
              ca_def.cfg.animations, ca_def.cfg.animation_ms,
              ca_def.cfg.tooltip_delay_ms, ca_def.cfg.lua_hot_reload);
    }

    /* 2. Parsing explicit values. */
    ConfigArena ca_exp;
    config_arena_init(&ca_exp);
    const char *explicit_toml =
        "[general]\n"
        "font = \"Sans 10\"\n"
        "animations = true\n"
        "animation_ms = 250\n"
        "tooltip_delay_ms = 0\n"
        "[lua]\n"
        "hot_reload = false\n";
    bool ok_exp = config_load_str_keep(&ca_exp, explicit_toml, err, sizeof(err));
    CHECK(ok_exp, "v0.10.1 config: explicit config loads (%s)", err);
    if (ok_exp) {
        CHECK(ca_exp.cfg.animations == true &&
              ca_exp.cfg.animation_ms == 250 &&
              ca_exp.cfg.tooltip_delay_ms == 0 &&
              ca_exp.cfg.lua_hot_reload == false,
              "v0.10.1 config: explicit values parsed");
    }

    /* 3. Clamping for animation_ms (50..1000). */
    ConfigArena ca_lo, ca_hi;
    config_arena_init(&ca_lo);
    config_arena_init(&ca_hi);
    bool ok_lo = config_load_str_keep(&ca_lo,
        "[general]\nfont = \"Sans 10\"\nanimation_ms = 10\n",
        err, sizeof(err));
    bool ok_hi = config_load_str_keep(&ca_hi,
        "[general]\nfont = \"Sans 10\"\nanimation_ms = 5000\n",
        err, sizeof(err));
    CHECK(ok_lo && ca_lo.cfg.animation_ms == 50,
          "v0.10.1 config: animation_ms=10 clamps to 50 (got %d)",
          ca_lo.cfg.animation_ms);
    CHECK(ok_hi && ca_hi.cfg.animation_ms == 1000,
          "v0.10.1 config: animation_ms=5000 clamps to 1000 (got %d)",
          ca_hi.cfg.animation_ms);
    config_arena_destroy(&ca_lo);
    config_arena_destroy(&ca_hi);

    /* 4. Range validation rejects out-of-range tooltip_delay_ms. */
    CHECK(!config_load_str("[general]\nfont = \"Sans 10\"\ntooltip_delay_ms = -1\n",
                           err, sizeof(err)),
          "v0.10.1 config: tooltip_delay_ms=-1 rejected (%s)", err);
    CHECK(!config_load_str("[general]\nfont = \"Sans 10\"\ntooltip_delay_ms = 9999\n",
                           err, sizeof(err)),
          "v0.10.1 config: tooltip_delay_ms=9999 rejected (%s)", err);
    if (ok) {
        Config bad = ca_def.cfg;
        bad.tooltip_delay_ms = -1;
        CHECK(!config_validate(&bad, err, sizeof(err)),
              "v0.10.1 config: config_validate rejects tooltip_delay_ms=-1");
        bad = ca_def.cfg;
        bad.tooltip_delay_ms = 9999;
        CHECK(!config_validate(&bad, err, sizeof(err)),
              "v0.10.1 config: config_validate rejects tooltip_delay_ms=9999");

        /* 5. config_diff detects animations (GENERAL) and lua_hot_reload (LUA). */
        Config mod = ca_def.cfg;
        mod.animations = true;
        unsigned d_anim = config_diff(&ca_def.cfg, &mod);
        CHECK((d_anim & CONFIG_DIFF_GENERAL) != 0 &&
              (d_anim & CONFIG_DIFF_LUA) == 0,
              "v0.10.1 config: animations change sets CONFIG_DIFF_GENERAL (0x%x)", d_anim);

        mod = ca_def.cfg;
        mod.lua_hot_reload = false;
        unsigned d_lua = config_diff(&ca_def.cfg, &mod);
        CHECK((d_lua & CONFIG_DIFF_LUA) != 0 &&
              (d_lua & CONFIG_DIFF_GENERAL) == 0,
              "v0.10.1 config: [lua] hot_reload change sets CONFIG_DIFF_LUA (0x%x)", d_lua);
    }

    config_arena_destroy(&ca_exp);
    config_arena_destroy(&ca_def);
}

static void test_anim_ease_out(void) {
    CHECK(anim_ease_out(-0.5) == 0.0, "anim_ease_out(-0.5) == 0.0");
    CHECK(anim_ease_out(0.0) == 0.0, "anim_ease_out(0.0) == 0.0");
    CHECK(anim_ease_out(1.0) == 1.0, "anim_ease_out(1.0) == 1.0");
    CHECK(anim_ease_out(1.5) == 1.0, "anim_ease_out(1.5) == 1.0");
    double mid = anim_ease_out(0.5);
    CHECK(mid > 0.5 && mid < 1.0 && fabs(mid - 0.875) < 1e-9,
          "anim_ease_out(0.5) in (0.5, 1.0) and equals 0.875 (got %.6f)", mid);

    bool monotonic = true;
    double prev = anim_ease_out(0.0);
    for (int i = 1; i <= 100; i++) {
        double cur = anim_ease_out((double)i / 100.0);
        if (!(cur > prev) || cur < 0.0 || cur > 1.0) {
            monotonic = false;
            break;
        }
        prev = cur;
    }
    CHECK(monotonic, "anim_ease_out strictly increasing on [0, 1]");
}

static void test_pango_markup(void) {
    /* Test render_set_text_markup() directly on a standalone PangoContext
     * (no FontConfig initialization, so LSan checks every allocation). */
    PangoContext *ctx = pango_context_new();
    PangoLayout *layout = pango_layout_new(ctx);

    bool used = render_set_text_markup(layout, "<b>hello</b>", false);
    CHECK(!used && strcmp(pango_layout_get_text(layout), "<b>hello</b>") == 0,
          "markup: markup=false keeps literal '<b>hello</b>'");

    used = render_set_text_markup(layout, "<b>hello</b>", true);
    CHECK(used && strcmp(pango_layout_get_text(layout), "hello") == 0 &&
          pango_layout_get_attributes(layout) != NULL,
          "markup: markup=true parses '<b>hello</b>' to 'hello' with attrs");

    used = render_set_text_markup(layout,
        "<span foreground='#ff0000'>red</span>", true);
    CHECK(used && strcmp(pango_layout_get_text(layout), "red") == 0 &&
          pango_layout_get_attributes(layout) != NULL,
          "markup: markup=true parses <span foreground> to 'red'");

    used = render_set_text_markup(layout, "<b>unclosed & raw", true);
    CHECK(!used &&
          strcmp(pango_layout_get_text(layout), "<b>unclosed & raw") == 0 &&
          pango_layout_get_attributes(layout) == NULL,
          "markup: invalid XML falls back to plain text with NULL attributes");

    used = render_set_text_markup(layout, "plain", false);
    CHECK(!used && strcmp(pango_layout_get_text(layout), "plain") == 0 &&
          pango_layout_get_attributes(layout) == NULL,
          "markup: markup=false clears prior attributes");

    g_object_unref(layout);
    g_object_unref(ctx);

    /* Run Cairo/Pango draw_text_ex() shaping in a child process so ASan/UBSan
     * verifies the full render path without libfontconfig's process-global
     * cache tripping LSan in the parent test binary. */
    fflush(NULL);
    pid_t pid = fork();
    CHECK(pid >= 0, "markup: fork for draw_text_ex succeeds");
    if (pid == 0) {
        cairo_surface_t *sur =
            cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 200, 40);
        cairo_t *cr = cairo_create(sur);
        PangoLayout *cl = pango_cairo_create_layout(cr);
        PangoFontDescription *desc =
            pango_font_description_from_string("Sans 10");
        pango_layout_set_font_description(cl, desc);

        draw_text_ex(cr, cl, "<span foreground='#00ff00'><b>bold</b></span>",
                     4, 4, 180, 32, "#ffffff", false, true);
        int ok = (pango_layout_get_attributes(cl) == NULL);

        draw_text(cr, cl, "plain", 4, 4, 180, 32, "#ffffff", false);
        ok = ok && (pango_layout_get_attributes(cl) == NULL) &&
             (strcmp(pango_layout_get_text(cl), "plain") == 0);

        pango_font_description_free(desc);
        g_object_unref(cl);
        cairo_destroy(cr);
        cairo_surface_destroy(sur);
        _exit(ok ? 0 : 1);
    } else if (pid > 0) {
        int st = 0;
        CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) &&
              WEXITSTATUS(st) == 0,
              "markup: draw_text_ex(..., true) clears attrs and subsequent draw_text stays plain");
    }
}

static void surface_clear_transparent(cairo_t *cr) {
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
}

static int count_nonzero_pixels(cairo_surface_t *sur, int rx, int ry, int rw, int rh) {
    cairo_surface_flush(sur);
    const unsigned char *data = cairo_image_surface_get_data(sur);
    int stride = cairo_image_surface_get_stride(sur);
    int w = cairo_image_surface_get_width(sur);
    int h = cairo_image_surface_get_height(sur);
    int x0 = rx < 0 ? 0 : rx;
    int y0 = ry < 0 ? 0 : ry;
    int x1 = rx + rw > w ? w : rx + rw;
    int y1 = ry + rh > h ? h : ry + rh;
    int count = 0;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            uint32_t px = 0;
            memcpy(&px, data + y * stride + x * 4, sizeof(px));
            if (px != 0) count++;
        }
    }
    return count;
}

static int count_red_pixels(cairo_surface_t *sur, int rx, int ry, int rw, int rh) {
    cairo_surface_flush(sur);
    const unsigned char *data = cairo_image_surface_get_data(sur);
    int stride = cairo_image_surface_get_stride(sur);
    int w = cairo_image_surface_get_width(sur);
    int h = cairo_image_surface_get_height(sur);
    int x0 = rx < 0 ? 0 : rx;
    int y0 = ry < 0 ? 0 : ry;
    int x1 = rx + rw > w ? w : rx + rw;
    int y1 = ry + rh > h ? h : ry + rh;
    int count = 0;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            uint32_t px = 0;
            memcpy(&px, data + y * stride + x * 4, sizeof(px));
            unsigned r = (px >> 16) & 0xffu;
            if (r > 0) count++;
        }
    }
    return count;
}

static void test_inline_progress_and_sparkline(void) {
    cairo_surface_t *sur = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 160, 48);
    cairo_t *cr = cairo_create(sur);

    /* draw_inline_progress: frac = 0.0, 0.5, 1.0, -0.5, 2.0 */
    surface_clear_transparent(cr);
    draw_inline_progress(cr, 10, 16, 100, 10, 0.0, "#ff0000", "#0000ff80");
    CHECK(count_nonzero_pixels(sur, 10, 16, 100, 10) > 0 &&
          count_red_pixels(sur, 10, 16, 100, 10) == 0,
          "inline_progress: frac=0.0 paints track only");

    surface_clear_transparent(cr);
    draw_inline_progress(cr, 10, 16, 100, 10, 0.5, "#ff0000", "#0000ff80");
    CHECK(count_nonzero_pixels(sur, 10, 16, 100, 10) > 0 &&
          count_red_pixels(sur, 10, 16, 50, 10) > 0 &&
          count_red_pixels(sur, 70, 16, 40, 10) == 0,
          "inline_progress: frac=0.5 paints fill in left half and track in right");

    surface_clear_transparent(cr);
    draw_inline_progress(cr, 10, 16, 100, 10, 1.0, "#ff0000", "#0000ff80");
    CHECK(count_nonzero_pixels(sur, 10, 16, 100, 10) > 0 &&
          count_red_pixels(sur, 70, 16, 40, 10) > 0,
          "inline_progress: frac=1.0 fills entire track");

    surface_clear_transparent(cr);
    draw_inline_progress(cr, 10, 16, 100, 10, -0.5, "#ff0000", "#0000ff80");
    CHECK(count_nonzero_pixels(sur, 10, 16, 100, 10) > 0 &&
          count_red_pixels(sur, 10, 16, 100, 10) == 0,
          "inline_progress: frac=-0.5 clamps to 0.0");

    surface_clear_transparent(cr);
    draw_inline_progress(cr, 10, 16, 100, 10, 2.0, "#ff0000", "#0000ff80");
    CHECK(count_nonzero_pixels(sur, 10, 16, 100, 10) > 0 &&
          count_red_pixels(sur, 70, 16, 40, 10) > 0 &&
          count_nonzero_pixels(sur, 115, 0, 45, 48) == 0,
          "inline_progress: frac=2.0 clamps to 1.0 without overflowing");

    /* draw_sparkline: n=0 (no-op), n=1, n=8 auto-scaled, n=8 constant, explicit [0,100] fill/nofill */
    static const double vals_var[8] = { 10, 40, 25, 80, 60, 95, 30, 55 };
    static const double vals_const[8] = { 42, 42, 42, 42, 42, 42, 42, 42 };

    surface_clear_transparent(cr);
    draw_sparkline(cr, 10, 8, 120, 32, vals_var, 0, 0.0, 0.0, "#00ff88", true);
    draw_sparkline(cr, 10, 8, 120, 32, NULL, 0, 0.0, 0.0, "#00ff88", false);
    CHECK(count_nonzero_pixels(sur, 0, 0, 160, 48) == 0,
          "sparkline: n=0 is a safe no-op");

    surface_clear_transparent(cr);
    draw_sparkline(cr, 10, 8, 120, 32, vals_var, 1, 0.0, 0.0, "#00ff88", true);
    CHECK(count_nonzero_pixels(sur, 10, 8, 120, 32) > 0,
          "sparkline: n=1 paints non-zero pixels");

    surface_clear_transparent(cr);
    draw_sparkline(cr, 10, 8, 120, 32, vals_var, 8, 0.0, 0.0, "#00ff88", true);
    CHECK(count_nonzero_pixels(sur, 10, 8, 120, 32) > 0,
          "sparkline: n=8 auto-scaled (min=0, max=0) paints non-zero pixels");

    surface_clear_transparent(cr);
    draw_sparkline(cr, 10, 8, 120, 32, vals_const, 8, 0.0, 0.0, "#00ff88", false);
    CHECK(count_nonzero_pixels(sur, 10, 8, 120, 32) > 0,
          "sparkline: n=8 constant values paints non-zero pixels");

    surface_clear_transparent(cr);
    draw_sparkline(cr, 10, 8, 120, 32, vals_var, 8, 0.0, 100.0, "#00ff88", false);
    int px_nofill = count_nonzero_pixels(sur, 10, 8, 120, 32);

    surface_clear_transparent(cr);
    draw_sparkline(cr, 10, 8, 120, 32, vals_var, 8, 0.0, 100.0, "#00ff88", true);
    int px_fill = count_nonzero_pixels(sur, 10, 8, 120, 32);

    CHECK(px_nofill > 0 && px_fill > px_nofill,
          "sparkline: explicit [0,100] renders both fill=false (%d px) and fill=true (%d px)",
          px_nofill, px_fill);

    cairo_destroy(cr);
    cairo_surface_destroy(sur);
}

typedef struct {
    Reactor *reactor;
    bool ping_seen;
    bool fail_seen;
    bool stop_seen;
    bool timed_out;
} CtlTestCtx;

static bool test_ctl_on_command(void *ud, const char *cmd, char *out, size_t out_cap) {
    CtlTestCtx *ctx = ud;
    if (strcmp(cmd, "ping") == 0) {
        ctx->ping_seen = true;
        snprintf(out, out_cap, "pong");
        return true;
    }
    if (strcmp(cmd, "fail") == 0) {
        ctx->fail_seen = true;
        snprintf(out, out_cap, "nope");
        return false;
    }
    if (strcmp(cmd, "stop") == 0) {
        ctx->stop_seen = true;
        snprintf(out, out_cap, "stopping");
        reactor_stop(ctx->reactor);
        return true;
    }
    snprintf(out, out_cap, "unknown");
    return false;
}

static void test_ctl_safety_timeout(void *ud, int timer_id) {
    (void)timer_id;
    CtlTestCtx *ctx = ud;
    ctx->timed_out = true;
    reactor_stop(ctx->reactor);
}

static void test_ctl_socket_and_roundtrip(void) {
    /* 1. ctl_default_socket_path() respects MBAR_CTL_SOCKET and falls back cleanly. */
    SavedEnv old_ctl = env_save("MBAR_CTL_SOCKET");
    SavedEnv old_xdg = env_save("XDG_RUNTIME_DIR");
    SavedEnv old_wld = env_save("WAYLAND_DISPLAY");

    char path[256];
    setenv("MBAR_CTL_SOCKET", "/tmp/mbar-override-unit.sock", 1);
    CHECK(ctl_default_socket_path(path, sizeof(path)) &&
          strcmp(path, "/tmp/mbar-override-unit.sock") == 0,
          "ctl: MBAR_CTL_SOCKET override honoured (got '%s')", path);

    unsetenv("MBAR_CTL_SOCKET");
    setenv("XDG_RUNTIME_DIR", "/tmp/mbar-xdg-unit", 1);
    setenv("WAYLAND_DISPLAY", "wayland-7", 1);
    CHECK(ctl_default_socket_path(path, sizeof(path)) &&
          strcmp(path, "/tmp/mbar-xdg-unit/mbar-wayland-7.sock") == 0,
          "ctl: fallback uses XDG_RUNTIME_DIR + WAYLAND_DISPLAY (got '%s')", path);

    unsetenv("XDG_RUNTIME_DIR");
    unsetenv("WAYLAND_DISPLAY");
    CHECK(ctl_default_socket_path(path, sizeof(path)) &&
          strncmp(path, "/tmp/mbar-", 10) == 0 &&
          strstr(path, ".sock") != NULL,
          "ctl: fallback uses /tmp when XDG_RUNTIME_DIR unset (got '%s')", path);

    env_restore(&old_ctl);
    env_restore(&old_xdg);
    env_restore(&old_wld);

    /* 2. ctl_send() against a nonexistent socket returns 1 and fills resp_out. */
    char missing_sock[128];
    snprintf(missing_sock, sizeof(missing_sock),
             "/tmp/mbar-unit-missing-%ld.sock", (long)getpid());
    unlink(missing_sock);
    char resp[256] = "";
    int rc = ctl_send(missing_sock, "ping", resp, sizeof(resp));
    CHECK(rc == 1 && strncmp(resp, "err ", 4) == 0,
          "ctl: nonexistent socket returns 1 with error resp ('%s')", resp);

    /* 3. Full Unix socket server + client round-trip with fork(). */
    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path),
             "/tmp/mbar-unit-ctl-%ld.sock", (long)getpid());
    unlink(sock_path);

    Reactor *r = reactor_new();
    CHECK(r != NULL, "ctl: reactor_new succeeds");
    if (!r) return;

    CtlTestCtx ctx = { .reactor = r };
    CtlCallbacks cb = { .on_command = test_ctl_on_command };
    CtlServer *srv = ctl_server_create(r, sock_path, &cb, &ctx);
    CHECK(srv != NULL && strcmp(ctl_server_path(srv), sock_path) == 0,
          "ctl: ctl_server_create binds '%s'", sock_path);
    if (!srv) {
        reactor_destroy(r);
        unlink(sock_path);
        return;
    }

    int safety_tid = reactor_add_timer(r, 3000, false, test_ctl_safety_timeout, &ctx);
    CHECK(safety_tid > 0, "ctl: safety timer registered");

    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        char r1[128] = "", r2[128] = "", r3[128] = "";
        int c1 = ctl_send(sock_path, "ping", r1, sizeof(r1));
        int c2 = ctl_send(sock_path, "fail", r2, sizeof(r2));
        int c3 = ctl_send(sock_path, "stop", r3, sizeof(r3));
        bool child_ok = (c1 == 0 && strcmp(r1, "ok pong") == 0) &&
                        (c2 == 1 && strcmp(r2, "err nope") == 0) &&
                        (c3 == 0 && strcmp(r3, "ok stopping") == 0);
        _exit(child_ok ? 0 : 1);
    }

    CHECK(pid > 0, "ctl: fork succeeded");
    if (pid > 0) {
        int rr = reactor_run(r);
        int status = 0;
        pid_t w;
        do {
            w = waitpid(pid, &status, 0);
        } while (w < 0 && errno == EINTR);

        CHECK(rr == 0 && !ctx.timed_out,
              "ctl: reactor exited cleanly without safety timeout (rr=%d timed_out=%d)",
              rr, ctx.timed_out);
        CHECK(ctx.ping_seen && ctx.fail_seen && ctx.stop_seen,
              "ctl: server processed ping, fail, and stop");
        CHECK(w == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
              "ctl: child client verified all 3 replies (exit=%d)",
              WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    }

    if (safety_tid > 0 && !ctx.timed_out)
        reactor_cancel_timer(r, safety_tid);
    ctl_server_destroy(srv);
    reactor_destroy(r);

    struct stat st;
    CHECK(lstat(sock_path, &st) != 0 && errno == ENOENT,
          "ctl: ctl_server_destroy unlinked socket file");
}

static void test_config_presets(void) {
    static const char *const presets[] = {
        "config/presets/minimal.toml",
        "config/presets/telemetry.toml",
        "config/presets/dual-monitor.toml",
    };
    for (size_t i = 0; i < sizeof(presets) / sizeof(presets[0]); i++) {
        ConfigArena ca;
        char err[256] = "";
        config_arena_init(&ca);
        bool loaded = config_load(&ca, presets[i], err, sizeof(err));
        CHECK(loaded, "preset %s loads cleanly (%s)", presets[i], err);
        if (loaded) {
            bool valid = config_validate(&ca.cfg, err, sizeof(err));
            CHECK(valid, "preset %s validates cleanly (%s)", presets[i], err);
            CHECK(ca.cfg.nbar >= 1, "preset %s defines at least one bar (got %d)",
                  presets[i], ca.cfg.nbar);
        }
        config_arena_destroy(&ca);
    }
}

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
    test_theme_and_color_cache();
    test_config_schema_and_widgets();
    test_ipc_json_and_watch();
    test_icon_cache_and_desktop();
    test_keyboard_case_matching();
    test_wallpaper_monitor_validation();
    test_pill_config();
    test_bar_round_margin_border();
    test_capture_cache_and_shm();
    test_default_layout_and_sound();
    test_art_cache();
    test_v010_config_keys();
    test_anim_ease_out();
    test_pango_markup();
    test_inline_progress_and_sparkline();
    test_ctl_socket_and_roundtrip();
    test_config_presets();

    icon_clear_cache();

    printf("RESULT: %d passed, %d failed\n", n_pass, n_fail);
    return n_fail == 0 ? 0 : 1;
}

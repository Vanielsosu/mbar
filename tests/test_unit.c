/* test_unit.c — plain assert-style unit tests for mbar's public APIs.
 *
 * No external framework: every check prints "PASS:"/"FAIL:" and the
 * process exits non-zero when any check fails. Built by `make test`
 * against src/config.c, src/icon.c, src/ipc.c, src/render.c, src/theme.c.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "config.h"
#include "icon.h"
#include "ipc.h"
#include "render.h"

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
    ConfigStore store;
    bool ok = config_load(&store, "tests/fixtures/config-minimal.toml",
                          err, sizeof(err));
    CHECK(ok, "config_load(config-minimal.toml) succeeds (%s)", err);
    if (ok) {
        Config *cfg = &store.cfg;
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
        CHECK(config_validate(cfg, err, sizeof(err)),
              "config_validate(minimal) succeeds (%s)", err);
    }

    /* Invalid fixture: bar height 4 is outside 8..512, so config_load()
     * must fail with a non-empty error message. */
    ConfigStore bad;
    ok = config_load(&bad, "tests/fixtures/config-invalid.toml",
                     err, sizeof(err));
    CHECK(!ok, "config_load(config-invalid.toml) fails");
    CHECK(err[0] != '\0', "config_load error message is non-empty (\"%s\")",
          err);

    /* Directly validate a hand-made config with a bad height. */
    Config cfg2;
    memset(&cfg2, 0, sizeof(cfg2));
    snprintf(cfg2.font, sizeof(cfg2.font), "sans 10");
    cfg2.refresh_interval_ms = 1000;
    cfg2.nbar = 1;
    cfg2.bars[0].height = 4; /* invalid: must be 8..512 */
    strcpy(cfg2.bars[0].position, "top");
    strcpy(cfg2.bars[0].layer, "top");
    err[0] = '\0';
    ok = config_validate(&cfg2, err, sizeof(err));
    CHECK(!ok, "config_validate(height=4) -> false");
    CHECK(err[0] != '\0', "config_validate error non-empty (\"%s\")", err);
}

/* ------------------------------------------------------------------ */
/* ipc_parse_* (src/ipc.c)                                            */
/* ------------------------------------------------------------------ */

static void test_ipc(void) {
    IpcMonitor mons[4];
    IpcClient clis[4];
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
    bool ok = ipc_parse_clients(clients_json, clis, 4, &count);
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
    ok = ipc_parse_monitors(mons_json, mons, 4, &count);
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
    ok = ipc_parse_tags(tags_json, mons, 4, &count);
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
    ok = ipc_parse_clients("not json", clis, 4, &count);
    CHECK(!ok, "ipc_parse_clients(\"not json\") -> false");
    ok = ipc_parse_monitors("{\"nope\":1}", mons, 4, &count);
    CHECK(!ok, "ipc_parse_monitors(missing key) -> false");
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
     * icons-path an uncached name misses cleanly. */
    icon_set_path("~");
    CHECK(icon_named("volume", 24) == NULL,
          "icon_named with icons-path=\"~\" misses cleanly");
    icon_set_path("icons");
}

/* ------------------------------------------------------------------ */

int main(void) {
    test_parse_color();
    test_config();
    test_ipc();
    test_clock();
    test_icons();

    printf("RESULT: %d passed, %d failed\n", n_pass, n_fail);
    return n_fail == 0 ? 0 : 1;
}

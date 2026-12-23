/* keyboard.h — keyboard layout indicator widget. */
#ifndef MP_KEYBOARD_H
#define MP_KEYBOARD_H

#include <ctype.h>
#include <glob.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bar.h"
#include "config.h"
#include "widget.h"

#define KEYBOARD_MAX_LAYOUTS 16

typedef struct {
    char code[32];
    char variant[32];
    char label[68];
} KeyboardLayoutEntry;

struct Widget *keyboard_widget_create(struct Bar *bar, const Config *cfg);

/* Push a layout string (from "watch keyboardlayout") to the keyboard widget.
 * Returns false when `w` is not a keyboard widget or the layout is empty. */
bool keyboard_widget_apply_layout(struct Widget *w, const char *layout);

/* Tell the keyboard widget whether the compositor watch stream is active.
 * When active, the widget stops polling "get keyboardlayout"; when it drops
 * out, the interval-based polling fallback resumes on the next tick. */
void keyboard_watch_set_active(bool active);
bool keyboard_watch_is_active(void);

/* ------------------------------------------------------------------ */
/* Pure layout list helpers (unit-tested without Wayland)              */
/* ------------------------------------------------------------------ */

static inline void kb_trim_slice(const char **start, const char **end) {
    const char *s = *start;
    const char *e = *end;
    while (s < e && isspace((unsigned char)*s)) s++;
    while (e > s && isspace((unsigned char)e[-1])) e--;
    if (e - s >= 2 &&
        ((*s == '"' && e[-1] == '"') || (*s == '\'' && e[-1] == '\''))) {
        s++;
        e--;
        while (s < e && isspace((unsigned char)*s)) s++;
        while (e > s && isspace((unsigned char)e[-1])) e--;
    }
    *start = s;
    *end = e;
}

static inline bool kb_str_ieq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static inline bool kb_str_icontains(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nlen) return true;
    }
    return false;
}

static inline const char *kb_next_csv_item(const char **cursor,
                                           const char **item_start,
                                           const char **item_end) {
    if (!cursor || !*cursor || **cursor == '\0') return NULL;
    const char *s = *cursor;
    const char *comma = strchr(s, ',');
    const char *e = comma ? comma : s + strlen(s);
    *cursor = comma ? comma + 1 : e;
    kb_trim_slice(&s, &e);
    *item_start = s;
    *item_end = e;
    return s;
}

static inline int kb_parse_layout_list(const char *layouts_csv,
                                       const char *variants_csv,
                                       KeyboardLayoutEntry *out, int max_out) {
    if (!layouts_csv || !out || max_out <= 0) return 0;
    const char *lcur = layouts_csv;
    const char *vcur = variants_csv ? variants_csv : "";
    int count = 0;
    while (count < max_out && *lcur) {
        const char *ls = NULL, *le = NULL;
        if (!kb_next_csv_item(&lcur, &ls, &le)) break;
        const char *vs = NULL, *ve = NULL;
        bool have_var = (*vcur != '\0') && kb_next_csv_item(&vcur, &vs, &ve);
        if (ls == le) continue;

        KeyboardLayoutEntry *e = &out[count];
        memset(e, 0, sizeof(*e));
        size_t cn = (size_t)(le - ls);
        if (cn >= sizeof(e->code)) cn = sizeof(e->code) - 1;
        memcpy(e->code, ls, cn);
        e->code[cn] = '\0';

        if (have_var && vs < ve) {
            size_t vn = (size_t)(ve - vs);
            if (vn >= sizeof(e->variant)) vn = sizeof(e->variant) - 1;
            memcpy(e->variant, vs, vn);
            e->variant[vn] = '\0';
        }

        if (e->variant[0])
            snprintf(e->label, sizeof(e->label), "%s (%s)", e->code, e->variant);
        else
            snprintf(e->label, sizeof(e->label), "%s", e->code);
        count++;
    }
    return count;
}

static inline void kb_expand_home_path(const char *in, char *out, size_t len) {
    if (!out || len == 0) return;
    out[0] = '\0';
    if (!in || !in[0]) return;
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            size_t hlen = strlen(home);
            size_t rlen = strlen(in + 1);
            if (hlen >= len) hlen = len - 1;
            memcpy(out, home, hlen);
            size_t rem = len - 1 - hlen;
            if (rlen > rem) rlen = rem;
            if (rlen > 0) memcpy(out + hlen, in + 1, rlen);
            out[hlen + rlen] = '\0';
            return;
        }
    }
    size_t n = strlen(in);
    if (n >= len) n = len - 1;
    memcpy(out, in, n);
    out[n] = '\0';
}

static inline void kb_resolve_include_path(const char *parent_path,
                                           const char *raw, char *out,
                                           size_t len) {
    if (!out || len == 0) return;
    out[0] = '\0';
    if (!raw || !raw[0]) return;
    if (raw[0] == '~' && (raw[1] == '/' || raw[1] == '\0')) {
        kb_expand_home_path(raw, out, len);
        return;
    }
    if (raw[0] == '/' || !parent_path || !parent_path[0]) {
        kb_expand_home_path(raw, out, len);
        return;
    }
    const char *slash = strrchr(parent_path, '/');
    if (!slash) {
        kb_expand_home_path(raw, out, len);
        return;
    }
    size_t dlen = (size_t)(slash - parent_path);
    if (dlen >= len) dlen = len - 1;
    memcpy(out, parent_path, dlen);
    size_t pos = dlen;
    if (pos + 1 < len) out[pos++] = '/';
    size_t rlen = strlen(raw);
    if (rlen > len - 1 - pos) rlen = len - 1 - pos;
    if (rlen > 0) memcpy(out + pos, raw, rlen);
    out[pos + rlen] = '\0';
}

static inline void kb_scan_mango_file(const char *path, char *layouts,
                                      size_t lsz, char *variants, size_t vsz,
                                      int depth);

static inline void kb_scan_mango_text(const char *text, const char *cur_path,
                                      char *layouts, size_t lsz,
                                      char *variants, size_t vsz, int depth) {
    if (!text) return;
    const char *p = text;
    while (*p) {
        const char *line = p;
        const char *nl = strchr(p, '\n');
        const char *line_end = nl ? nl : p + strlen(p);
        p = nl ? nl + 1 : line_end;

        /* Strip comments outside quotes. */
        const char *eff_end = line;
        char quote = 0;
        for (const char *q = line; q < line_end; q++) {
            if (!quote && (*q == '"' || *q == '\'')) quote = *q;
            else if (quote && *q == quote) quote = 0;
            else if (!quote && *q == '#') break;
            eff_end = q + 1;
        }
        const char *s = line;
        while (s < eff_end && isspace((unsigned char)*s)) s++;
        if (s >= eff_end) continue;

        const char *eq = memchr(s, '=', (size_t)(eff_end - s));
        if (!eq) continue;
        const char *k_end = eq;
        while (k_end > s && isspace((unsigned char)k_end[-1])) k_end--;
        const char *v_start = eq + 1;
        const char *v_end = eff_end;
        kb_trim_slice(&v_start, &v_end);

        size_t klen = (size_t)(k_end - s);
        size_t vlen = (size_t)(v_end - v_start);
        if (klen == strlen("xkb_rules_layout") &&
            memcmp(s, "xkb_rules_layout", klen) == 0) {
            if (vlen >= lsz) vlen = lsz - 1;
            memcpy(layouts, v_start, vlen);
            layouts[vlen] = '\0';
        } else if (klen == strlen("xkb_rules_variant") &&
                   memcmp(s, "xkb_rules_variant", klen) == 0) {
            if (vlen >= vsz) vlen = vsz - 1;
            memcpy(variants, v_start, vlen);
            variants[vlen] = '\0';
        } else if (cur_path && depth < 8 && vlen > 0 &&
                   ((klen == strlen("source") &&
                     memcmp(s, "source", klen) == 0) ||
                    (klen == strlen("source_optional") &&
                     memcmp(s, "source_optional", klen) == 0))) {
            char raw[512];
            size_t n = vlen < sizeof(raw) - 1 ? vlen : sizeof(raw) - 1;
            memcpy(raw, v_start, n);
            raw[n] = '\0';
            char resolved[1024];
            kb_resolve_include_path(cur_path, raw, resolved, sizeof(resolved));
            if (resolved[0]) {
                if (strpbrk(resolved, "*?[") != NULL) {
                    glob_t g;
                    memset(&g, 0, sizeof(g));
                    if (glob(resolved, 0, NULL, &g) == 0) {
                        for (size_t gi = 0; gi < g.gl_pathc; gi++)
                            kb_scan_mango_file(g.gl_pathv[gi], layouts, lsz,
                                               variants, vsz, depth + 1);
                    }
                    globfree(&g);
                } else {
                    kb_scan_mango_file(resolved, layouts, lsz, variants, vsz,
                                       depth + 1);
                }
            }
        }
    }
}

static inline void kb_scan_mango_file(const char *path, char *layouts,
                                      size_t lsz, char *variants, size_t vsz,
                                      int depth) {
    if (!path || !path[0] || depth > 8) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 1024 * 1024) { fclose(f); return; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return; }
    size_t nread = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nread] = '\0';
    kb_scan_mango_text(buf, path, layouts, lsz, variants, vsz, depth);
    free(buf);
}

static inline int kb_parse_mango_config(const char *text,
                                        KeyboardLayoutEntry *out, int max_out) {
    if (!text || !out || max_out <= 0) return 0;
    char layouts[512] = "";
    char variants[512] = "";
    kb_scan_mango_text(text, NULL, layouts, sizeof(layouts),
                       variants, sizeof(variants), 0);
    if (!layouts[0]) return 0;
    return kb_parse_layout_list(layouts, variants, out, max_out);
}

static inline int kb_parse_mango_file(const char *path,
                                      KeyboardLayoutEntry *out, int max_out) {
    if (!path || !path[0] || !out || max_out <= 0) return 0;
    char layouts[512] = "";
    char variants[512] = "";
    kb_scan_mango_file(path, layouts, sizeof(layouts),
                       variants, sizeof(variants), 0);
    if (!layouts[0]) return 0;
    return kb_parse_layout_list(layouts, variants, out, max_out);
}

static inline const char *kb_xkb_display_hint(const char *code) {
    static const struct {
        const char *code;
        const char *name;
    } hints[] = {
        { "us", "English (US)" },
        { "gb", "English (UK)" },
        { "ru", "Russian" },
        { "de", "German" },
        { "fr", "French" },
        { "es", "Spanish" },
        { "it", "Italian" },
        { "pt", "Portuguese" },
        { "br", "Portuguese (Brazil)" },
        { "ua", "Ukrainian" },
        { "by", "Belarusian" },
        { "kz", "Kazakh" },
        { "pl", "Polish" },
        { "cz", "Czech" },
        { "sk", "Slovak" },
        { "hu", "Hungarian" },
        { "ro", "Romanian" },
        { "bg", "Bulgarian" },
        { "rs", "Serbian" },
        { "hr", "Croatian" },
        { "si", "Slovenian" },
        { "se", "Swedish" },
        { "no", "Norwegian" },
        { "fi", "Finnish" },
        { "dk", "Danish" },
        { "nl", "Dutch" },
        { "be", "Belgian" },
        { "at", "German (Austria)" },
        { "ch", "Switzerland" },
        { "ca", "Canada" },
        { "tr", "Turkish" },
        { "gr", "Greek" },
        { "il", "Hebrew" },
        { "ar", "Arabic" },
        { "jp", "Japanese" },
        { "kr", "Korean" },
        { "cn", "Chinese" },
        { "ee", "Estonian" },
        { "lv", "Latvian" },
        { "lt", "Lithuanian" },
    };
    if (!code || !code[0]) return NULL;
    for (size_t i = 0; i < sizeof(hints) / sizeof(hints[0]); i++) {
        if (kb_str_ieq(code, hints[i].code)) return hints[i].name;
    }
    return NULL;
}

static inline bool kb_code_matches_name(const char *code, const char *current) {
    if (!code || !current || !code[0] || !current[0]) return false;
    if (kb_str_ieq(code, current)) return true;
    const char *hint = kb_xkb_display_hint(code);
    if (hint) {
        if (kb_str_icontains(current, hint)) return true;
        if (kb_str_ieq(code, "us") && kb_str_icontains(current, "English") &&
            kb_str_icontains(current, "US"))
            return true;
        if (kb_str_ieq(code, "gb") && kb_str_icontains(current, "English") &&
            kb_str_icontains(current, "UK"))
            return true;
        if (kb_str_ieq(code, "us") && kb_str_icontains(current, "American"))
            return true;
        /* Match base language name (e.g. "de" -> "German") when no country
         * qualifier is present in the hint. */
        if (!strchr(hint, '(') && kb_str_icontains(current, hint))
            return true;
    }
    return false;
}

static inline int kb_match_layout_index(const char *current,
                                        const KeyboardLayoutEntry *entries,
                                        int count) {
    if (!current || !current[0] || !entries || count <= 0) return -1;
    /* 1. Exact label match. */
    for (int i = 0; i < count; i++) {
        if (kb_str_ieq(entries[i].label, current)) return i;
    }
    /* 2. Base layout match with variant match. */
    for (int i = 0; i < count; i++) {
        if (entries[i].variant[0] &&
            kb_code_matches_name(entries[i].code, current) &&
            kb_str_icontains(current, entries[i].variant))
            return i;
    }
    /* 3. Base layout match preferring entries without a variant. */
    for (int i = 0; i < count; i++) {
        if (!entries[i].variant[0] &&
            kb_code_matches_name(entries[i].code, current))
            return i;
    }
    /* 4. Any base layout match. */
    for (int i = 0; i < count; i++) {
        if (kb_code_matches_name(entries[i].code, current))
            return i;
    }
    return -1;
}

/* Build a MangoWM `switch_keyboard_layout` dispatch string.
 * MangoWM's switch_keyboard_layout expects a 1-based layout index (1..N) and
 * subtracts 1 internally; 0 or no argument cycles to the next layout.
 *   target_idx >= 0 -> "switch_keyboard_layout,<target_idx + 1>"
 *   target_idx < 0  -> "switch_keyboard_layout" (compositor next cycle) */
static inline void kb_format_switch_cmd(int target_idx, char *out,
                                        size_t outlen) {
    if (!out || outlen == 0) return;
    if (target_idx >= 0)
        snprintf(out, outlen, "switch_keyboard_layout,%d", target_idx + 1);
    else
        snprintf(out, outlen, "switch_keyboard_layout");
}

/* Build a MangoWM dispatch string for cycling forward (step > 0) or backward
 * (step < 0). Forward cycling always uses bare "switch_keyboard_layout" so
 * MangoWM advances its XKB group natively without relying on layout-name
 * matching; backward cycling targets the 1-based previous layout index when
 * the current layout matches an entry in `entries`. */
static inline void kb_format_cycle_cmd(const char *current,
                                       const KeyboardLayoutEntry *entries,
                                       int count, int step,
                                       char *out, size_t outlen) {
    if (step < 0 && count >= 2) {
        int cur = kb_match_layout_index(current, entries, count);
        if (cur >= 0) {
            int prev = (cur - 1 + count) % count;
            kb_format_switch_cmd(prev, out, outlen);
            return;
        }
    }
    kb_format_switch_cmd(-1, out, outlen);
}

#endif

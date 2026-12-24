/* keyboard_parse.c — keyboard layout list parsing, MangoWM config include
 * scanning, and XKB display-name matching (unit-tested without Wayland). */

#include "keyboard.h"

#include <ctype.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static void kb_trim_slice(const char **start, const char **end) {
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

static const char *kb_next_csv_item(const char **cursor,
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

int kb_parse_layout_list(const char *layouts_csv, const char *variants_csv,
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

void kb_expand_home_path(const char *in, char *out, size_t len) {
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

static void kb_resolve_include_path(const char *parent_path, const char *raw,
                                    char *out, size_t len) {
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

static void kb_scan_mango_file(const char *path, char *layouts, size_t lsz,
                               char *variants, size_t vsz, int depth);

static void kb_scan_mango_text(const char *text, const char *cur_path,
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

static void kb_scan_mango_file(const char *path, char *layouts, size_t lsz,
                               char *variants, size_t vsz, int depth) {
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

int kb_parse_mango_config(const char *text, KeyboardLayoutEntry *out,
                          int max_out) {
    if (!text || !out || max_out <= 0) return 0;
    char layouts[512] = "";
    char variants[512] = "";
    kb_scan_mango_text(text, NULL, layouts, sizeof(layouts),
                       variants, sizeof(variants), 0);
    if (!layouts[0]) return 0;
    return kb_parse_layout_list(layouts, variants, out, max_out);
}

int kb_parse_mango_file(const char *path, KeyboardLayoutEntry *out,
                        int max_out) {
    if (!path || !path[0] || !out || max_out <= 0) return 0;
    char layouts[512] = "";
    char variants[512] = "";
    kb_scan_mango_file(path, layouts, sizeof(layouts),
                       variants, sizeof(variants), 0);
    if (!layouts[0]) return 0;
    return kb_parse_layout_list(layouts, variants, out, max_out);
}

static const struct {
    const char *code;
    const char *name;
} kb_xkb_hints[] = {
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

static const char *kb_xkb_display_hint(const char *code) {
    if (!code || !code[0]) return NULL;
    for (size_t i = 0; i < sizeof(kb_xkb_hints) / sizeof(kb_xkb_hints[0]); i++) {
        if (strcasecmp(code, kb_xkb_hints[i].code) == 0)
            return kb_xkb_hints[i].name;
    }
    return NULL;
}

static bool kb_code_matches_name(const char *code, const char *current) {
    if (!code || !current || !code[0] || !current[0]) return false;
    if (strcasecmp(code, current) == 0) return true;
    const char *hint = kb_xkb_display_hint(code);
    if (hint) {
        if (strcasestr(current, hint) != NULL) return true;
        if (strcasecmp(code, "us") == 0 &&
            strcasestr(current, "English") != NULL &&
            strcasestr(current, "US") != NULL)
            return true;
        if (strcasecmp(code, "gb") == 0 &&
            strcasestr(current, "English") != NULL &&
            strcasestr(current, "UK") != NULL)
            return true;
        if (strcasecmp(code, "us") == 0 &&
            strcasestr(current, "American") != NULL)
            return true;
    }
    return false;
}

int kb_match_layout_index(const char *current,
                          const KeyboardLayoutEntry *entries, int count) {
    if (!current || !current[0] || !entries || count <= 0) return -1;
    /* 1. Exact label match. */
    for (int i = 0; i < count; i++) {
        if (strcasecmp(entries[i].label, current) == 0) return i;
    }
    /* 2. Base layout match with variant match. */
    for (int i = 0; i < count; i++) {
        if (entries[i].variant[0] &&
            kb_code_matches_name(entries[i].code, current) &&
            strcasestr(current, entries[i].variant) != NULL)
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
void kb_format_switch_cmd(int target_idx, char *out, size_t outlen) {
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
void kb_format_cycle_cmd(const char *current,
                         const KeyboardLayoutEntry *entries, int count,
                         int step, char *out, size_t outlen) {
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

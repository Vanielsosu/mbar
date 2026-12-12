#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Minimal TOML subset parser                                          */
/* Supports: [table], [table.sub], key = value, basic strings,        */
/* integers, booleans, and simple arrays of strings/ints.             */
/* Comments with '#'.                                                 */
/* ------------------------------------------------------------------ */

typedef enum {
    TOK_NONE,
    TOK_STRING,
    TOK_INT,
    TOK_BOOL,
    TOK_ARRAY,
} TokType;

typedef struct {
    TokType type;
    char *s;   /* string value (owned) */
    long i;    /* int value */
    bool b;    /* bool value */
    char **arr; /* array of strings (owned) */
    size_t arr_len;
} Value;

static void value_free(Value *v) {
    if (!v) return;
    free(v->s);
    if (v->arr) {
        for (size_t i = 0; i < v->arr_len; i++) free(v->arr[i]);
        free(v->arr);
    }
    v->s = NULL;
    v->arr = NULL;
    v->arr_len = 0;
}

typedef struct {
    const char *src;
    size_t pos;
    size_t len;
    int line;
} Parser;

static void p_skip_ws(Parser *p) {
    while (p->pos < p->len) {
        char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\r') {
            p->pos++;
        } else if (c == '\n') {
            p->line++;
            p->pos++;
        } else if (c == '#') {
            while (p->pos < p->len && p->src[p->pos] != '\n') p->pos++;
        } else {
            break;
        }
    }
}

static bool p_peek(Parser *p, char c) {
    p_skip_ws(p);
    return p->pos < p->len && p->src[p->pos] == c;
}

static bool p_consume(Parser *p, char c) {
    p_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == c) {
        p->pos++;
        return true;
    }
    return false;
}

/* Read a basic string "..." with escape handling. */
static char *p_read_string(Parser *p) {
    p_skip_ws(p);
    if (p->pos >= p->len || p->src[p->pos] != '"') return NULL;
    p->pos++;
    /* find closing quote, handling escapes */
    size_t cap = 64;
    char *out = malloc(cap);
    size_t n = 0;
    while (p->pos < p->len) {
        char c = p->src[p->pos];
        if (c == '\\') {
            p->pos++;
            if (p->pos >= p->len) break;
            char e = p->src[p->pos];
            char r = e;
            if (e == 'n') r = '\n';
            else if (e == 't') r = '\t';
            else if (e == 'r') r = '\r';
            if (n + 1 >= cap) { cap *= 2; out = realloc(out, cap); }
            out[n++] = r;
            p->pos++;
        } else if (c == '"') {
            p->pos++;
            if (n + 1 >= cap) { cap += 1; out = realloc(out, cap); }
            out[n] = '\0';
            return out;
        } else {
            if (n + 1 >= cap) { cap *= 2; out = realloc(out, cap); }
            out[n++] = c;
            p->pos++;
        }
    }
    free(out);
    return NULL;
}

static long p_read_int(Parser *p) {
    p_skip_ws(p);
    char *end = NULL;
    long v = strtol(p->src + p->pos, &end, 10);
    if (end == p->src + p->pos) return 0;
    p->pos = (size_t)(end - p->src);
    return v;
}

static bool p_read_bool(Parser *p) {
    p_skip_ws(p);
    if (p->pos + 4 <= p->len && strncmp(p->src + p->pos, "true", 4) == 0) {
        p->pos += 4;
        return true;
    }
    if (p->pos + 5 <= p->len && strncmp(p->src + p->pos, "false", 5) == 0) {
        p->pos += 5;
        return false;
    }
    return false;
}

static bool p_read_value(Parser *p, Value *v) {
    memset(v, 0, sizeof(*v));
    p_skip_ws(p);
    if (p->pos >= p->len) return false;
    char c = p->src[p->pos];
    if (c == '"') {
        v->type = TOK_STRING;
        v->s = p_read_string(p);
        return v->s != NULL;
    }
    if (c == '[') {
        v->type = TOK_ARRAY;
        p->pos++;
        size_t cap = 4;
        v->arr = malloc(cap * sizeof(char *));
        v->arr_len = 0;
        while (1) {
            p_skip_ws(p);
            if (p->pos >= p->len) break;
            if (p->src[p->pos] == ']') { p->pos++; break; }
            char *item = NULL;
            if (p->src[p->pos] == '"') {
                item = p_read_string(p);
            } else {
                /* int item */
                long iv = p_read_int(p);
                char buf[32];
                snprintf(buf, sizeof(buf), "%ld", iv);
                item = strdup(buf);
            }
            if (!item) break;
            if (v->arr_len + 1 >= cap) {
                cap *= 2;
                v->arr = realloc(v->arr, cap * sizeof(char *));
            }
            v->arr[v->arr_len++] = item;
            p_skip_ws(p);
            if (p->pos < p->len && p->src[p->pos] == ',') p->pos++;
        }
        return true;
    }
    if (c == 't' || c == 'f') {
        v->type = TOK_BOOL;
        v->b = p_read_bool(p);
        return true;
    }
    if (c == '-' || c == '+' || isdigit((unsigned char)c)) {
        v->type = TOK_INT;
        v->i = p_read_int(p);
        return true;
    }
    return false;
}

/* Read a bare key (letters, digits, underscore, dash, dot). */
static char *p_read_key(Parser *p) {
    p_skip_ws(p);
    size_t start = p->pos;
    while (p->pos < p->len) {
        char c = p->src[p->pos];
        if (isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.') {
            p->pos++;
        } else {
            break;
        }
    }
    if (p->pos == start) return NULL;
    size_t n = p->pos - start;
    char *k = malloc(n + 1);
    memcpy(k, p->src + start, n);
    k[n] = '\0';
    return k;
}

/* ------------------------------------------------------------------ */
/* Config defaults                                                     */
/* ------------------------------------------------------------------ */

static void config_defaults(Config *c) {
    memset(c, 0, sizeof(*c));
    snprintf(c->bar_position, sizeof(c->bar_position), "top");
    c->bar_height = 32;
    c->bar_opacity = 100;
    snprintf(c->bar_background, sizeof(c->bar_background), "#1e1e2eff");
    snprintf(c->bar_foreground, sizeof(c->bar_foreground), "#d4d4d4ff");
    c->exclusive = true;
    c->autohide = false;
    c->hide_delay_ms = 300;
    c->show_delay_ms = 100;
    c->hidden_by_default = false;

    snprintf(c->font_primary, sizeof(c->font_primary), "JetBrainsMono Nerd Font");
    snprintf(c->font_icon, sizeof(c->font_icon), "JetBrainsMono Nerd Font");
    c->font_size = 13;

    c->tag_count = 9;
    snprintf(c->tag_mode, sizeof(c->tag_mode), "index");
    snprintf(c->tag_active_bg, sizeof(c->tag_active_bg), "#83e0f2ff");
    snprintf(c->tag_active_fg, sizeof(c->tag_active_fg), "#1e1e2eff");
    snprintf(c->tag_occupied_bg, sizeof(c->tag_occupied_bg), "#3a3a3aff");
    snprintf(c->tag_occupied_fg, sizeof(c->tag_occupied_fg), "#d4d4d4ff");
    snprintf(c->tag_empty_bg, sizeof(c->tag_empty_bg), "#2a2a2aff");
    snprintf(c->tag_empty_fg, sizeof(c->tag_empty_fg), "#808080ff");
    snprintf(c->tag_urgent_bg, sizeof(c->tag_urgent_bg), "#ad401fff");
    snprintf(c->tag_urgent_fg, sizeof(c->tag_urgent_fg), "#ffffffff");
    c->tag_show_count = true;

    c->taskbar_enabled = true;
    snprintf(c->taskbar_active_bg, sizeof(c->taskbar_active_bg), "#3a3a3aff");
    snprintf(c->taskbar_active_fg, sizeof(c->taskbar_active_fg), "#ffffffff");
    snprintf(c->taskbar_inactive_bg, sizeof(c->taskbar_inactive_bg), "#2a2a2aff");
    snprintf(c->taskbar_inactive_fg, sizeof(c->taskbar_inactive_fg), "#b0b0b0ff");
    c->taskbar_max_width = 200;

    c->tray_enabled = true;
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static void set_str(char *dst, size_t dstlen, const char *src) {
    if (!src) return;
    snprintf(dst, dstlen, "%s", src);
}

static bool str_eq(const char *a, const char *b) {
    return a && b && strcmp(a, b) == 0;
}

/* ------------------------------------------------------------------ */
/* Main load                                                           */
/* ------------------------------------------------------------------ */

bool config_load(ConfigStore *store, const char *path, char *err, size_t errlen) {
    memset(store, 0, sizeof(*store));
    config_defaults(&store->cfg);

    FILE *f = fopen(path, "rb");
    if (!f) {
        if (err) snprintf(err, errlen, "cannot open %s", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); if (err) snprintf(err, errlen, "ftell failed"); return false; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); if (err) snprintf(err, errlen, "oom"); return false; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    buf[rd] = '\0';
    fclose(f);

    Parser p = { .src = buf, .pos = 0, .len = rd, .line = 1 };
    char cur_table[128] = "";

    while (p.pos < p.len) {
        p_skip_ws(&p);
        if (p.pos >= p.len) break;

        if (p_peek(&p, '[')) {
            p.pos++;
            bool table_array = false;
            if (p_peek(&p, '[')) { table_array = true; p.pos++; }
            char *tname = p_read_key(&p);
            if (!tname) { if (err) snprintf(err, errlen, "bad table at line %d", p.line); free(buf); return false; }
            if (!p_consume(&p, ']')) { free(tname); if (err) snprintf(err, errlen, "unterminated table at line %d", p.line); free(buf); return false; }
            if (table_array && !p_consume(&p, ']')) { free(tname); if (err) snprintf(err, errlen, "unterminated table-array at line %d", p.line); free(buf); return false; }
            set_str(cur_table, sizeof(cur_table), tname);
            free(tname);
            continue;
        }

        char *key = p_read_key(&p);
        if (!key) {
            /* skip unknown char */
            p.pos++;
            continue;
        }
        if (!p_consume(&p, '=')) {
            if (err) snprintf(err, errlen, "expected '=' after key '%s' at line %d", key, p.line);
            free(key);
            free(buf);
            return false;
        }
        Value v;
        if (!p_read_value(&p, &v)) {
            if (err) snprintf(err, errlen, "bad value for '%s' at line %d", key, p.line);
            free(key);
            free(buf);
            return false;
        }

        Config *c = &store->cfg;
        const char *k = key;

        /* general */
        if (str_eq(k, "position") && v.type == TOK_STRING) set_str(c->bar_position, sizeof(c->bar_position), v.s);
        else if (str_eq(k, "height") && v.type == TOK_INT) c->bar_height = (int)v.i;
        else if (str_eq(k, "opacity") && v.type == TOK_INT) c->bar_opacity = (int)v.i;
        else if (str_eq(k, "background") && v.type == TOK_STRING) set_str(c->bar_background, sizeof(c->bar_background), v.s);
        else if (str_eq(k, "foreground") && v.type == TOK_STRING) set_str(c->bar_foreground, sizeof(c->bar_foreground), v.s);
        else if (str_eq(k, "exclusive") && v.type == TOK_BOOL) c->exclusive = v.b;
        else if (str_eq(k, "margin_top") && v.type == TOK_INT) c->margin_top = (int)v.i;
        else if (str_eq(k, "margin_right") && v.type == TOK_INT) c->margin_right = (int)v.i;
        else if (str_eq(k, "margin_bottom") && v.type == TOK_INT) c->margin_bottom = (int)v.i;
        else if (str_eq(k, "margin_left") && v.type == TOK_INT) c->margin_left = (int)v.i;
        else if (str_eq(k, "autohide") && v.type == TOK_BOOL) c->autohide = v.b;
        else if (str_eq(k, "hide_delay_ms") && v.type == TOK_INT) c->hide_delay_ms = (int)v.i;
        else if (str_eq(k, "show_delay_ms") && v.type == TOK_INT) c->show_delay_ms = (int)v.i;
        else if (str_eq(k, "hidden_by_default") && v.type == TOK_BOOL) c->hidden_by_default = v.b;
        /* fonts */
        else if (str_eq(k, "font") && v.type == TOK_STRING) set_str(c->font_primary, sizeof(c->font_primary), v.s);
        else if (str_eq(k, "font_icon") && v.type == TOK_STRING) set_str(c->font_icon, sizeof(c->font_icon), v.s);
        else if (str_eq(k, "font_size") && v.type == TOK_INT) c->font_size = (int)v.i;
        /* tags */
        else if (str_eq(k, "tag_count") && v.type == TOK_INT) c->tag_count = (int)v.i;
        else if (str_eq(k, "tag_mode") && v.type == TOK_STRING) set_str(c->tag_mode, sizeof(c->tag_mode), v.s);
        else if (str_eq(k, "tag_active_bg") && v.type == TOK_STRING) set_str(c->tag_active_bg, sizeof(c->tag_active_bg), v.s);
        else if (str_eq(k, "tag_active_fg") && v.type == TOK_STRING) set_str(c->tag_active_fg, sizeof(c->tag_active_fg), v.s);
        else if (str_eq(k, "tag_occupied_bg") && v.type == TOK_STRING) set_str(c->tag_occupied_bg, sizeof(c->tag_occupied_bg), v.s);
        else if (str_eq(k, "tag_occupied_fg") && v.type == TOK_STRING) set_str(c->tag_occupied_fg, sizeof(c->tag_occupied_fg), v.s);
        else if (str_eq(k, "tag_empty_bg") && v.type == TOK_STRING) set_str(c->tag_empty_bg, sizeof(c->tag_empty_bg), v.s);
        else if (str_eq(k, "tag_empty_fg") && v.type == TOK_STRING) set_str(c->tag_empty_fg, sizeof(c->tag_empty_fg), v.s);
        else if (str_eq(k, "tag_urgent_bg") && v.type == TOK_STRING) set_str(c->tag_urgent_bg, sizeof(c->tag_urgent_bg), v.s);
        else if (str_eq(k, "tag_urgent_fg") && v.type == TOK_STRING) set_str(c->tag_urgent_fg, sizeof(c->tag_urgent_fg), v.s);
        else if (str_eq(k, "tag_show_count") && v.type == TOK_BOOL) c->tag_show_count = v.b;
        /* taskbar */
        else if (str_eq(k, "taskbar") && v.type == TOK_BOOL) c->taskbar_enabled = v.b;
        else if (str_eq(k, "taskbar_active_bg") && v.type == TOK_STRING) set_str(c->taskbar_active_bg, sizeof(c->taskbar_active_bg), v.s);
        else if (str_eq(k, "taskbar_active_fg") && v.type == TOK_STRING) set_str(c->taskbar_active_fg, sizeof(c->taskbar_active_fg), v.s);
        else if (str_eq(k, "taskbar_inactive_bg") && v.type == TOK_STRING) set_str(c->taskbar_inactive_bg, sizeof(c->taskbar_inactive_bg), v.s);
        else if (str_eq(k, "taskbar_inactive_fg") && v.type == TOK_STRING) set_str(c->taskbar_inactive_fg, sizeof(c->taskbar_inactive_fg), v.s);
        else if (str_eq(k, "taskbar_max_width") && v.type == TOK_INT) c->taskbar_max_width = (int)v.i;
        /* tray */
        else if (str_eq(k, "tray") && v.type == TOK_BOOL) c->tray_enabled = v.b;

        /* per-monitor overrides: keys inside [monitor."NAME"] or [monitor.NAME] */
        if (strncmp(cur_table, "monitor", 7) == 0) {
            /* find or create override entry */
            MonitorOverride *mo = NULL;
            /* extract monitor name from table: monitor."DP-1" or monitor.DP-1 */
            const char *mn = strchr(cur_table, '.');
            if (mn) mn++; else mn = cur_table + 7;
            /* strip quotes */
            char clean[64];
            size_t ci = 0;
            for (const char *q = mn; *q && ci < sizeof(clean) - 1; q++) {
                if (*q != '"') clean[ci++] = *q;
            }
            clean[ci] = '\0';
            for (int i = 0; i < store->monitor_count; i++) {
                if (str_eq(store->monitors[i].monitor_name, clean)) { mo = &store->monitors[i]; break; }
            }
            if (!mo && store->monitor_count < MAX_MONITOR_OVERRIDES) {
                mo = &store->monitors[store->monitor_count++];
                memset(mo, 0, sizeof(*mo));
                set_str(mo->monitor_name, sizeof(mo->monitor_name), clean);
            }
            if (mo) {
                mo->has_overrides = true;
                if (str_eq(k, "height") && v.type == TOK_INT) snprintf(mo->bar_height, sizeof(mo->bar_height), "%d", (int)v.i);
                else if (str_eq(k, "position") && v.type == TOK_STRING) set_str(mo->bar_position, sizeof(mo->bar_position), v.s);
                else if (str_eq(k, "font") && v.type == TOK_STRING) set_str(mo->font_primary, sizeof(mo->font_primary), v.s);
                else if (str_eq(k, "font_size") && v.type == TOK_INT) mo->font_size = (int)v.i;
                else if (str_eq(k, "tag_mode") && v.type == TOK_STRING) set_str(mo->tag_mode, sizeof(mo->tag_mode), v.s);
                else if (str_eq(k, "taskbar") && v.type == TOK_BOOL) mo->taskbar_enabled = v.b;
                else if (str_eq(k, "autohide") && v.type == TOK_BOOL) mo->autohide = v.b;
            }
        }

        value_free(&v);
        free(key);
    }

    free(buf);
    return true;
}

const MonitorOverride *config_monitor_override(const ConfigStore *store,
                                               const char *monitor_name) {
    for (int i = 0; i < store->monitor_count; i++) {
        const MonitorOverride *mo = &store->monitors[i];
        /* exact match */
        if (str_eq(mo->monitor_name, monitor_name)) return mo;
        /* regex-ish: if name starts with ^ and ends with $, do substring/regex */
        size_t mlen = strlen(mo->monitor_name);
        if (mlen >= 2 && mo->monitor_name[0] == '^' && mo->monitor_name[mlen-1] == '$') {
            /* simple: strip ^$ and compare */
            char inner[64];
            snprintf(inner, sizeof(inner), "%.*s", (int)(mlen - 2), mo->monitor_name + 1);
            if (str_eq(inner, monitor_name)) return mo;
        }
    }
    return NULL;
}

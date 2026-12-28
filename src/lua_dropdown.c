/* lua_dropdown.c — declarative card drop-down model, layout, Cairo rendering,
 * and pointer/scroll/slider/tick interaction for Lua widgets.
 * Extracted from lua_widget.c. */

#include "lua_widget_internal.h"

#include <linux/input.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client-protocol.h>

#include <cairo/cairo.h>
#include <lauxlib.h>
#include <pango/pangocairo.h>

#include "art_cache.h"
#include "bar.h"
#include "core/vec.h"
#include "icon.h"
#include "render.h"
#include "wayland.h"
#include "widget.h"
#include "widgets/widget_int.h"

#define LUA_DD_IMAGE_MIN        32
#define LUA_DD_IMAGE_MAX        96
#define LUA_DD_IMAGE_DEF        56
#define LUA_DD_DRAG_THROTTLE_MS 50
#define LUA_DD_IMAGE_URI_MAX    (512u * 1024u)

static void lw_dd_layout(LuaWidgetData *d);

static void dd_unref_ref(lua_State *ls, int *ref) {
    if (*ref != LUA_NOREF && ls)
        luaL_unref(ls, LUA_REGISTRYINDEX, *ref);
    *ref = LUA_NOREF;
}

/* Release every cached dropdown callback reference (items, sliders, buttons).
 * The item/card vectors are kept (and reused/grown) until widget destroy. */
void dd_unref_items(LuaWidgetData *d) {
    lua_State *ls = lua_host()->L;
    for (int i = 0; i < d->dd_nitems; i++) {
        LuaDDItem *it = &d->dd_items[i];
        dd_unref_ref(ls, &it->ref);
        dd_unref_ref(ls, &it->change_ref);
        dd_unref_ref(ls, &it->mute_ref);
        dd_unref_ref(ls, &it->action_ref);
        for (int j = 0; j < it->nbuttons && j < LUA_DD_BTN_MAX; j++)
            dd_unref_ref(ls, &it->buttons[j].ref);
        it->nbuttons = 0;
        free(it->image_uri);
        it->image_uri = NULL;
    }
    d->dd_nitems = 0;
    d->dd_ncards = 0;
}

/* Append one zeroed item to the unified dynamic dropdown vector. */
static LuaDDItem *dd_row_new(LuaWidgetData *d, int card_idx) {
    if (!VEC_GROW(d->dd_items, d->dd_items_cap, d->dd_nitems + 1, 16))
        return NULL;
    LuaDDItem *it = &d->dd_items[d->dd_nitems++];
    memset(it, 0, sizeof(*it));
    it->card_idx = card_idx;
    it->ref = LUA_NOREF;
    it->change_ref = LUA_NOREF;
    it->mute_ref = LUA_NOREF;
    it->action_ref = LUA_NOREF;
    for (int j = 0; j < LUA_DD_BTN_MAX; j++)
        it->buttons[j].ref = LUA_NOREF;
    return it;
}

static int dd_card_new(LuaWidgetData *d, const char *title) {
    if (!VEC_GROW(d->dd_cards, d->dd_cards_cap, d->dd_ncards + 1, 8))
        return -1;
    int idx = d->dd_ncards++;
    LuaDDCard *c = &d->dd_cards[idx];
    memset(c, 0, sizeof(*c));
    if (title && title[0])
        snprintf(c->title, sizeof(c->title), "%s", title);
    return idx;
}

static void lw_tbl_str(lua_State *ls, int tbl, const char *key,
                       char *dst, size_t n) {
    lua_getfield(ls, tbl, key);
    if (lua_isstring(ls, -1))
        snprintf(dst, n, "%s", lua_tostring(ls, -1));
    lua_pop(ls, 1);
}

static bool lw_tbl_bool(lua_State *ls, int tbl, const char *key, bool dflt) {
    lua_getfield(ls, tbl, key);
    bool v = lua_isnil(ls, -1) ? dflt : lua_toboolean(ls, -1);
    lua_pop(ls, 1);
    return v;
}

static double lw_tbl_num(lua_State *ls, int tbl, const char *key, double dflt) {
    lua_getfield(ls, tbl, key);
    double v = lua_isnumber(ls, -1) ? lua_tonumber(ls, -1) : dflt;
    lua_pop(ls, 1);
    return v;
}

static int lw_tbl_func_ref(lua_State *ls, int tbl, const char *key) {
    lua_getfield(ls, tbl, key);
    if (lua_isfunction(ls, -1))
        return luaL_ref(ls, LUA_REGISTRYINDEX);
    lua_pop(ls, 1);
    return LUA_NOREF;
}

static void lw_parse_dd_item(LuaWidgetData *d, lua_State *ls, int tbl_idx,
                             int card_idx) {
    int t = lua_absindex(ls, tbl_idx);
    char type[32] = "";
    lw_tbl_str(ls, t, "type", type, sizeof(type));

    if (strcmp(type, "card") == 0 || strcmp(type, "group") == 0) {
        char title[LUA_DROPDOWN_LINE] = "";
        lw_tbl_str(ls, t, "title", title, sizeof(title));
        int ci = card_idx;
        bool created = false;
        int before_n = d->dd_nitems;
        if (ci < 0) {
            ci = dd_card_new(d, title);
            if (ci >= 0) created = true;
        }
        lua_getfield(ls, t, "items");
        if (lua_istable(ls, -1)) {
            int sub = lua_absindex(ls, -1);
            int n = (int)lua_rawlen(ls, sub);
            for (int i = 1; i <= n; i++) {
                lua_rawgeti(ls, sub, i);
                if (lua_istable(ls, -1))
                    lw_parse_dd_item(d, ls, -1, ci);
                lua_pop(ls, 1);
            }
        }
        lua_pop(ls, 1);
        if (created && d->dd_nitems == before_n && ci == d->dd_ncards - 1)
            d->dd_ncards--;
        return;
    }

    bool sep = lw_tbl_bool(ls, t, "sep", false);
    if (sep || strcmp(type, "sep") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_SEP;
        it->sep = true;
        return;
    }

    if (strcmp(type, "header") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_HEADER;
        lw_tbl_str(ls, t, "label", it->label, sizeof(it->label));
        if (!it->label[0])
            lw_tbl_str(ls, t, "title", it->label, sizeof(it->label));
        return;
    }

    if (strcmp(type, "slider") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_SLIDER;
        lw_tbl_str(ls, t, "label", it->label, sizeof(it->label));
        lw_tbl_str(ls, t, "icon", it->icon, sizeof(it->icon));
        lw_tbl_str(ls, t, "value_text", it->value_text, sizeof(it->value_text));
        lw_tbl_str(ls, t, "action_label", it->action_label,
                   sizeof(it->action_label));
        it->min_v = lw_tbl_num(ls, t, "min", 0.0);
        it->max_v = lw_tbl_num(ls, t, "max", 100.0);
        if (it->max_v <= it->min_v) it->max_v = it->min_v + 100.0;
        it->value = lw_tbl_num(ls, t, "value", it->min_v);
        if (it->value < it->min_v) it->value = it->min_v;
        if (it->value > it->max_v) it->value = it->max_v;
        lua_getfield(ls, t, "mark");
        if (lua_isnumber(ls, -1)) {
            it->has_mark = true;
            it->mark_v = lua_tonumber(ls, -1);
        }
        lua_pop(ls, 1);
        it->warn_above = lw_tbl_bool(ls, t, "warn_above", false);
        it->muted = lw_tbl_bool(ls, t, "muted", false);
        it->disabled = lw_tbl_bool(ls, t, "disabled", false);
        it->action_active = lw_tbl_bool(ls, t, "action_active", false);
        it->change_ref = lw_tbl_func_ref(ls, t, "on_change");
        it->mute_ref = lw_tbl_func_ref(ls, t, "on_mute");
        it->action_ref = lw_tbl_func_ref(ls, t, "action_callback");
        it->ref = lw_tbl_func_ref(ls, t, "on_commit");
        if (it->ref == LUA_NOREF)
            it->ref = lw_tbl_func_ref(ls, t, "callback");
        if (!it->value_text[0] && it->min_v == 0.0 &&
            (it->max_v == 100.0 || it->max_v == 150.0)) {
            snprintf(it->value_text, sizeof(it->value_text), "%.0f%%",
                     it->value);
        }
        return;
    }

    if (strcmp(type, "image") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_IMAGE;
        const char *uri_keys[2] = { "path", "url" };
        for (int k = 0; k < 2 && !it->image_uri; k++) {
            lua_getfield(ls, t, uri_keys[k]);
            if (lua_isstring(ls, -1)) {
                size_t ulen = 0;
                const char *us = lua_tolstring(ls, -1, &ulen);
                if (us && ulen > 0 && ulen <= LUA_DD_IMAGE_URI_MAX) {
                    it->image_uri = malloc(ulen + 1);
                    if (it->image_uri) {
                        memcpy(it->image_uri, us, ulen);
                        it->image_uri[ulen] = '\0';
                    }
                }
            }
            lua_pop(ls, 1);
        }
        lw_tbl_str(ls, t, "fallback_icon", it->icon, sizeof(it->icon));
        if (!it->icon[0])
            lw_tbl_str(ls, t, "icon", it->icon, sizeof(it->icon));
        lw_tbl_str(ls, t, "title", it->label, sizeof(it->label));
        if (!it->label[0])
            lw_tbl_str(ls, t, "label", it->label, sizeof(it->label));
        lw_tbl_str(ls, t, "subtitle", it->subtitle, sizeof(it->subtitle));
        int sz = (int)lw_tbl_num(ls, t, "size", LUA_DD_IMAGE_DEF);
        if (sz < LUA_DD_IMAGE_MIN) sz = LUA_DD_IMAGE_MIN;
        if (sz > LUA_DD_IMAGE_MAX) sz = LUA_DD_IMAGE_MAX;
        it->image_size = sz;
        it->disabled = lw_tbl_bool(ls, t, "disabled", false);
        it->ref = lw_tbl_func_ref(ls, t, "callback");
        return;
    }

    if (strcmp(type, "action_row") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_ACTION_ROW;
        lua_getfield(ls, t, "buttons");
        if (lua_istable(ls, -1)) {
            int btbl = lua_absindex(ls, -1);
            int n = (int)lua_rawlen(ls, btbl);
            for (int i = 1; i <= n && it->nbuttons < LUA_DD_BTN_MAX; i++) {
                lua_rawgeti(ls, btbl, i);
                if (lua_istable(ls, -1)) {
                    int bt = lua_absindex(ls, -1);
                    LuaDDButton *btn = &it->buttons[it->nbuttons];
                    memset(btn, 0, sizeof(*btn));
                    btn->ref = LUA_NOREF;
                    lw_tbl_str(ls, bt, "label", btn->label, sizeof(btn->label));
                    lw_tbl_str(ls, bt, "icon", btn->icon, sizeof(btn->icon));
                    btn->active = lw_tbl_bool(ls, bt, "active", false);
                    btn->danger = lw_tbl_bool(ls, bt, "danger", false);
                    btn->disabled = lw_tbl_bool(ls, bt, "disabled", false);
                    btn->ref = lw_tbl_func_ref(ls, bt, "callback");
                    if (btn->label[0] || btn->icon[0])
                        it->nbuttons++;
                    else
                        dd_unref_ref(ls, &btn->ref);
                }
                lua_pop(ls, 1);
            }
        }
        lua_pop(ls, 1);
        return;
    }

    if (strcmp(type, "sparkline") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_SPARKLINE;
        lw_tbl_str(ls, t, "label", it->label, sizeof(it->label));
        lw_tbl_str(ls, t, "value_text", it->value_text, sizeof(it->value_text));
        lw_tbl_str(ls, t, "color", it->spark_color, sizeof(it->spark_color));
        it->markup = lw_tbl_bool(ls, t, "markup", false);
        it->spark_h = (int)lw_tbl_num(ls, t, "height", 36.0);
        if (it->spark_h < 18) it->spark_h = 18;
        if (it->spark_h > 96) it->spark_h = 96;
        lua_getfield(ls, t, "min");
        bool has_min = lua_isnumber(ls, -1);
        if (has_min) it->min_v = lua_tonumber(ls, -1);
        lua_pop(ls, 1);
        lua_getfield(ls, t, "max");
        bool has_max = lua_isnumber(ls, -1);
        if (has_max) it->max_v = lua_tonumber(ls, -1);
        lua_pop(ls, 1);
        it->spark_has_range = (has_min && has_max && it->max_v > it->min_v);
        lua_getfield(ls, t, "values");
        if (lua_istable(ls, -1)) {
            int vtbl = lua_absindex(ls, -1);
            int vn = (int)lua_rawlen(ls, vtbl);
            if (vn > LUA_SPARK_MAX) vn = LUA_SPARK_MAX;
            for (int i = 1; i <= vn; i++) {
                lua_rawgeti(ls, vtbl, i);
                if (lua_isnumber(ls, -1))
                    it->spark_vals[it->spark_n++] = lua_tonumber(ls, -1);
                lua_pop(ls, 1);
            }
        }
        lua_pop(ls, 1);
        return;
    }

    LuaDDItem *it = dd_row_new(d, card_idx);
    if (!it) return;
    it->kind = LUA_DD_ROW;
    lw_tbl_str(ls, t, "label", it->label, sizeof(it->label));
    lw_tbl_str(ls, t, "icon", it->icon, sizeof(it->icon));
    lw_tbl_str(ls, t, "value_text", it->value_text, sizeof(it->value_text));
    it->active = lw_tbl_bool(ls, t, "active", false);
    it->muted = lw_tbl_bool(ls, t, "muted", false);
    it->danger = lw_tbl_bool(ls, t, "danger", false);
    it->disabled = lw_tbl_bool(ls, t, "disabled", false);
    it->markup = lw_tbl_bool(ls, t, "markup", false);
    it->ref = lw_tbl_func_ref(ls, t, "callback");
}

/* Call M.dropdown(opts) and cache {width, height, title, lines|items}.
 * Supports legacy plain `lines`, legacy flat `items`, and declarative
 * grouped-card containers (card/group, header, slider, image, action_row). */
void refresh_dropdown(LuaWidgetData *d) {
    dd_unref_items(d);
    d->has_dd = false;
    d->dd_known = true;
    d->dd_interactive = false;
    d->dd_content_h = 0;
    d->dd_title[0] = '\0';
    d->dd_hover = -1; /* items are rebuilt below; drop any old hover target */
    if (d->broken || d->ref == LUA_NOREF) return;
    if (lw_call_hook(d, "dropdown", 0, true, 1, false) != LW_CALL_OK)
        return; /* keep the widget alive; just no drop-down */
    lua_State *ls = lua_host()->L;
    if (lua_istable(ls, -1)) {
        int root = lua_absindex(ls, -1);
        int w = (int)lw_tbl_num(ls, root, "width", 0);
        int h = (int)lw_tbl_num(ls, root, "height", 0);
        lw_tbl_str(ls, root, "title", d->dd_title, sizeof(d->dd_title));

        lua_getfield(ls, root, "items");
        if (lua_istable(ls, -1)) {
            int itbl = lua_absindex(ls, -1);
            d->dd_interactive = true;
            int n = (int)lua_rawlen(ls, itbl);
            for (int i = 1; i <= n; i++) {
                lua_rawgeti(ls, itbl, i);
                if (lua_istable(ls, -1))
                    lw_parse_dd_item(d, ls, -1, -1);
                lua_pop(ls, 1);
            }
            lua_pop(ls, 1); /* items field */
        } else {
            lua_pop(ls, 1); /* items field (nil) */
            /* Legacy style: lines = { "text", ... } — stored as static rows. */
            lua_getfield(ls, root, "lines");
            if (lua_istable(ls, -1)) {
                int ltbl = lua_absindex(ls, -1);
                int n = (int)lua_rawlen(ls, ltbl);
                for (int i = 1; i <= n; i++) {
                    lua_rawgeti(ls, ltbl, i);
                    if (lua_isstring(ls, -1)) {
                        LuaDDItem *it = dd_row_new(d, -1);
                        if (it) {
                            it->kind = LUA_DD_ROW;
                            snprintf(it->label, sizeof(it->label), "%s",
                                     lua_tostring(ls, -1));
                        }
                    }
                    lua_pop(ls, 1);
                }
            }
            lua_pop(ls, 1); /* lines field */
        }

        if (w > 0 && d->dd_nitems > 0) {
            d->dd_w = w;
            lw_dd_layout(d);
            if (h <= 0) {
                h = d->dd_content_h;
                if (h < 40) h = 40;
            }
            d->dd_h = h;
            d->has_dd = true;
        }
    }
    lua_pop(ls, 1); /* result */
}

static int lw_dd_item_height(const LuaDDItem *it) {
    switch (it->kind) {
    case LUA_DD_SEP:
        return LUA_DD_SEP_H;
    case LUA_DD_HEADER:
        return LUA_DD_HEADER_H;
    case LUA_DD_SLIDER:
        return it->label[0] ? LUA_DD_SLIDER_H : LUA_DD_SLIDER_SM_H;
    case LUA_DD_IMAGE: {
        int sz = it->image_size;
        if (sz < LUA_DD_IMAGE_MIN) sz = LUA_DD_IMAGE_DEF;
        if (sz > LUA_DD_IMAGE_MAX) sz = LUA_DD_IMAGE_MAX;
        return sz + 8;
    }
    case LUA_DD_ACTION_ROW:
        return LUA_DD_ACTION_H;
    case LUA_DD_SPARKLINE: {
        int sh = it->spark_h > 0 ? it->spark_h : 36;
        return sh + (it->label[0] || it->value_text[0] ? 22 : 6);
    }
    case LUA_DD_ROW:
    default:
        return LUA_DD_ITEM_H;
    }
}

static void lw_dd_item_rect(const LuaWidgetData *d, const LuaDDItem *it,
                            int *ix, int *iw) {
    if (it->card_idx >= 0 && it->card_idx < d->dd_ncards) {
        const LuaDDCard *c = &d->dd_cards[it->card_idx];
        *ix = c->x + DD_CARD_PAD;
        *iw = c->w - DD_CARD_PAD * 2;
    } else if (d->dd_ncards == 0) {
        *ix = DD_PAD + DD_CARD_PAD;
        *iw = d->dd_w - (DD_PAD + DD_CARD_PAD) * 2;
    } else {
        *ix = DD_PAD;
        *iw = d->dd_w - DD_PAD * 2;
    }
    if (*iw < 0) *iw = 0;
}

static int lw_dd_measure_text(PangoLayout *layout, const char *txt) {
    if (!txt || !txt[0]) return 0;
    if (!layout) return (int)strlen(txt) * 7;
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, txt, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    return pw;
}

static void lw_dd_layout_item(LuaDDItem *it, PangoLayout *layout,
                              int ix, int iy, int iw) {
    it->ry = iy;
    it->rh = lw_dd_item_height(it);
    it->track_x = it->track_y = it->track_w = it->track_h = 0;
    it->mute_x = it->mute_y = it->mute_w = it->mute_h = 0;
    it->act_x = it->act_y = it->act_w = it->act_h = 0;
    for (int b = 0; b < LUA_DD_BTN_MAX; b++) {
        it->buttons[b].rx = it->buttons[b].ry = 0;
        it->buttons[b].rw = it->buttons[b].rh = 0;
    }

    if (it->kind == LUA_DD_SLIDER) {
        int cx = ix;
        int right_end = ix + iw;
        int ctrl_y = it->label[0] ? (iy + 20) : iy;
        int ctrl_h = it->label[0] ? 26 : 28;
        if (it->mute_ref != LUA_NOREF) {
            int mw = 24, mh = 22;
            it->mute_x = cx;
            it->mute_y = ctrl_y + (ctrl_h - mh) / 2;
            it->mute_w = mw;
            it->mute_h = mh;
            cx += mw + 6;
        } else if (it->icon[0] && icon_named(it->icon, 16)) {
            cx += 16 + 6;
        }
        if (it->action_label[0] || it->action_ref != LUA_NOREF) {
            int tw = lw_dd_measure_text(layout,
                                        it->action_label[0] ? it->action_label
                                                            : "...");
            int aw = tw + 16;
            if (aw < 32) aw = 32;
            if (aw > 96) aw = 96;
            int ah = 22;
            it->act_w = aw;
            it->act_h = ah;
            it->act_x = right_end - aw;
            it->act_y = ctrl_y + (ctrl_h - ah) / 2;
            right_end = it->act_x - 8;
        } else if (!it->label[0] && it->value_text[0]) {
            right_end -= 42;
        }
        int tx = cx + 6;
        int tw = (right_end - cx) - 12;
        if (tw >= 16) {
            it->track_x = tx;
            it->track_y = ctrl_y;
            it->track_w = tw;
            it->track_h = ctrl_h;
        }
    } else if (it->kind == LUA_DD_ACTION_ROW && it->nbuttons > 0) {
        int nb = it->nbuttons;
        int gap = 6;
        int total_gap = gap * (nb - 1);
        int bh = it->rh - 6;
        int by = iy + 3;
        int avail = iw - total_gap;
        if (avail < 0) avail = 0;
        int bw = avail / nb;
        int rem = avail - bw * nb;
        int bx = ix;
        for (int b = 0; b < nb; b++) {
            int w_b = bw + (b < rem ? 1 : 0);
            it->buttons[b].rx = bx;
            it->buttons[b].ry = by;
            it->buttons[b].rw = w_b > 0 ? w_b : 0;
            it->buttons[b].rh = bh;
            bx += w_b + gap;
        }
    }
}

/* Single source of truth for dropdown card/row/control coordinates in content
 * space (before scroll offset) and total d->dd_content_h. */
static void lw_dd_layout(LuaWidgetData *d) {
    if (!d || d->dd_w <= 0) {
        if (d) d->dd_content_h = 0;
        return;
    }
    if (!d->dd_interactive) {
        int h = d->dd_nitems * 22 + 12;
        if (h < 40) h = 40;
        d->dd_content_h = h;
        return;
    }
    PangoLayout *layout = d->bar ? bar_dd_layout(d->bar) : NULL;
    if (layout && d->bar)
        pango_layout_set_font_description(layout, bar_font(d->bar));

    int y = DD_PAD;
    if (d->dd_title[0])
        y = DD_PAD - 4 + LUA_DD_TITLE_H;

    bool ended_with_gap = false;
    if (d->dd_ncards == 0 && d->dd_nitems > 0) {
        /* Wrap flat legacy `items` inside an implicit card box. */
        int ix = DD_PAD + DD_CARD_PAD;
        int iw = d->dd_w - (DD_PAD + DD_CARD_PAD) * 2;
        if (iw < 0) iw = 0;
        y += DD_CARD_PAD_Y;
        for (int i = 0; i < d->dd_nitems; i++) {
            lw_dd_layout_item(&d->dd_items[i], layout, ix, y, iw);
            y += d->dd_items[i].rh;
        }
        y += DD_CARD_PAD_Y + DD_CARD_GAP;
        ended_with_gap = true;
    } else {
        int i = 0;
        while (i < d->dd_nitems) {
            int ci = d->dd_items[i].card_idx;
            if (ci >= 0 && ci < d->dd_ncards) {
                LuaDDCard *c = &d->dd_cards[ci];
                c->x = DD_PAD;
                c->y = y;
                c->w = d->dd_w - DD_PAD * 2;
                if (c->w < 1) c->w = 1;
                int cy = y + DD_CARD_PAD_Y;
                if (c->title[0]) cy += DD_CARD_HEADER_H;
                int ix = c->x + DD_CARD_PAD;
                int iw = c->w - DD_CARD_PAD * 2;
                if (iw < 0) iw = 0;
                while (i < d->dd_nitems && d->dd_items[i].card_idx == ci) {
                    lw_dd_layout_item(&d->dd_items[i], layout, ix, cy, iw);
                    cy += d->dd_items[i].rh;
                    i++;
                }
                cy += DD_CARD_PAD_Y;
                c->h = cy - c->y;
                y = cy + DD_CARD_GAP;
                ended_with_gap = true;
            } else {
                int ix = DD_PAD;
                int iw = d->dd_w - DD_PAD * 2;
                if (iw < 0) iw = 0;
                lw_dd_layout_item(&d->dd_items[i], layout, ix, y, iw);
                y += d->dd_items[i].rh + 2;
                ended_with_gap = false;
                i++;
            }
        }
    }
    if (ended_with_gap) y -= DD_CARD_GAP;
    y += DD_PAD;
    if (y < 40) y = 40;
    d->dd_content_h = y;
}


static int lw_dd_view_h(const LuaWidgetData *d) {
    if (d->bar && d->widget && bar_dropdown_is_open(d->bar) &&
        bar_dropdown_owner(d->bar) == d->widget) {
        int bh = bar_dropdown_height(d->bar);
        if (bh > 0) return bh;
    }
    return d->dd_h;
}

static void lw_dd_clamp_scroll(LuaWidgetData *d, int view_h) {
    int max_scroll = d->dd_content_h - view_h;
    if (max_scroll < 0) max_scroll = 0;
    if (d->dd_scroll_y < 0) d->dd_scroll_y = 0;
    if (d->dd_scroll_y > max_scroll) d->dd_scroll_y = max_scroll;
}

static void lw_refresh_open_dropdown_impl(LuaWidgetData *d, bool rearm_tick) {
    if (!d || d->broken || !d->bar || !d->widget) return;
    if (!bar_dropdown_is_open(d->bar) ||
        bar_dropdown_owner(d->bar) != d->widget)
        return;
    if (d->dd_drag_item >= 0) return;

    int saved_scroll = d->dd_scroll_y;
    int prev_w = bar_dropdown_width(d->bar);
    int prev_h = bar_dropdown_height(d->bar);
    refresh_dropdown(d);
    if (!d->has_dd) {
        bar_dropdown_close(d->bar);
        return;
    }
    d->dd_scroll_y = saved_scroll;
    int max_h = bar_dropdown_max_height(d->bar);
    int want_h = d->dd_h > max_h ? max_h : d->dd_h;
    d->dd_stable_h = want_h;
    d->dd_shrink_since = 0;
    lw_dd_clamp_scroll(d, want_h);
    if (d->dd_w != prev_w || want_h != prev_h)
        bar_dropdown_resize(d->bar, d->dd_w, want_h);
    else
        bar_dropdown_redraw(d->bar);

    if (rearm_tick && d->dd_tick_ms <= 0 && lw_has_hook(d, "dropdown_tick"))
        d->dd_tick_ms = 1000;
    if (d->dd_tick_ms > 0)
        bar_dropdown_set_next_tick(d->bar, render_now_ms() + d->dd_tick_ms);
}

void lw_refresh_open_dropdown(LuaWidgetData *d) {
    lw_refresh_open_dropdown_impl(d, true);
}

static void lw_art_ready(void *ud) {
    LuaWidgetData *d = ud;
    if (!d || d->broken) return;
    if (d->bar && d->widget && bar_dropdown_is_open(d->bar) &&
        bar_dropdown_owner(d->bar) == d->widget) {
        bar_dropdown_redraw(d->bar);
    }
}

void lw_dd_size(struct Widget *w, int *width, int *height) {
    LuaWidgetData *d = w->data;
    if (d->dd_open_fresh) {
        d->dd_open_fresh = false;
    } else {
        d->dd_tick_ms = lw_has_hook(d, "dropdown_tick") ? 1000 : 0;
        refresh_dropdown(d);
    }
    *width = d->has_dd ? d->dd_w : 0;
    *height = d->has_dd ? d->dd_h : 0;
    if (d->has_dd && d->dd_h > 0 && d->bar) {
        int max_h = bar_dropdown_max_height(d->bar);
        int h = d->dd_h > max_h ? max_h : d->dd_h;
        d->dd_stable_h = h;
        d->dd_shrink_since = 0;
    }
}

/* Hit-target encoding: (item_idx << 4) | subctrl, or -1 for none.
 * subctrl: 0 = main row/image, 1 = slider mute, 2 = slider action,
 *          3 = slider track, 4+b = action_row button b. */
static int lw_dd_hit(const LuaWidgetData *d, int x, int y) {
    if (!d->has_dd || !d->dd_interactive) return -1;
    int view_h = lw_dd_view_h(d);
    if (x < 0 || x >= d->dd_w || y < 0 || y >= view_h) return -1;
    int cy = y + d->dd_scroll_y;
    for (int i = 0; i < d->dd_nitems; i++) {
        const LuaDDItem *it = &d->dd_items[i];
        if (cy < it->ry || cy >= it->ry + it->rh) continue;
        switch (it->kind) {
        case LUA_DD_ROW: {
            if (it->disabled || it->ref == LUA_NOREF) return -1;
            int ix = 0, iw = 0;
            lw_dd_item_rect(d, it, &ix, &iw);
            if (x >= ix - 4 && x < ix + iw + 4) return (i << 4) | 0;
            return -1;
        }
        case LUA_DD_IMAGE: {
            if (it->disabled || it->ref == LUA_NOREF) return -1;
            int ix = 0, iw = 0;
            lw_dd_item_rect(d, it, &ix, &iw);
            if (x >= ix && x < ix + iw) return (i << 4) | 0;
            return -1;
        }
        case LUA_DD_SLIDER:
            if (it->disabled) return -1;
            if (it->mute_w > 0 && it->mute_ref != LUA_NOREF &&
                x >= it->mute_x && x < it->mute_x + it->mute_w &&
                cy >= it->mute_y && cy < it->mute_y + it->mute_h)
                return (i << 4) | 1;
            if (it->act_w > 0 && it->action_ref != LUA_NOREF &&
                x >= it->act_x && x < it->act_x + it->act_w &&
                cy >= it->act_y && cy < it->act_y + it->act_h)
                return (i << 4) | 2;
            if (it->track_w > 0 &&
                x >= it->track_x - 6 && x < it->track_x + it->track_w + 6 &&
                cy >= it->track_y && cy < it->track_y + it->track_h)
                return (i << 4) | 3;
            return -1;
        case LUA_DD_ACTION_ROW:
            for (int b = 0; b < it->nbuttons && b < LUA_DD_BTN_MAX; b++) {
                const LuaDDButton *btn = &it->buttons[b];
                if (!btn->disabled && btn->ref != LUA_NOREF &&
                    x >= btn->rx && x < btn->rx + btn->rw &&
                    cy >= btn->ry && cy < btn->ry + btn->rh)
                    return (i << 4) | (4 + b);
            }
            return -1;
        case LUA_DD_SEP:
        case LUA_DD_HEADER:
        default:
            return -1;
        }
    }
    return -1;
}

static double lw_slider_val_at(const LuaDDItem *it, int x) {
    if (it->track_w <= 0 || it->max_v <= it->min_v) return it->value;
    double t = (double)(x - it->track_x) / (double)it->track_w;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    return it->min_v + t * (it->max_v - it->min_v);
}

int lw_dd_hover_id(struct Widget *w, int x, int y) {
    LuaWidgetData *d = w->data;
    if (d->dd_drag_item >= 0) return -2;
    return lw_dd_hit(d, x, y);
}

void lw_dd_motion(Widget *w, int x, int y) {
    LuaWidgetData *d = w->data;
    if (d->dd_drag_item >= 0) {
        if (d->dd_drag_item < d->dd_nitems &&
            d->dd_items[d->dd_drag_item].kind == LUA_DD_SLIDER) {
            LuaDDItem *it = &d->dd_items[d->dd_drag_item];
            double val = lw_slider_val_at(it, x);
            d->dd_drag_val = val;
            it->value = val;
            long long now = render_now_ms();
            if (it->change_ref != LUA_NOREF &&
                now - d->dd_drag_last_ms >= LUA_DD_DRAG_THROTTLE_MS) {
                d->dd_drag_last_ms = now;
                int cref = it->change_ref;
                lw_invoke_slider_ref(d, cref, val, "slider on_change", false);
            }
        }
        return;
    }
    d->dd_hover = (x < 0 || y < 0) ? -1 : lw_dd_hit(d, x, y);
}

void lw_dd_scroll(struct Widget *w, int axis, int delta) {
    LuaWidgetData *d = w->data;
    if (axis != 0 || !d || !d->has_dd || delta == 0) return;
    int view_h = lw_dd_view_h(d);
    if (d->dd_content_h <= view_h) {
        d->dd_scroll_y = 0;
        return;
    }
    d->dd_scroll_y += -(delta * 2);
    lw_dd_clamp_scroll(d, view_h);
}

bool lw_dd_busy(struct Widget *w) {
    LuaWidgetData *d = w->data;
    return d && d->dd_drag_item >= 0;
}

void lw_dd_tick(struct Widget *w, long long now_ms) {
    LuaWidgetData *d = w->data;
    if (!d || d->broken || !w->bar) return;
    if (!bar_dropdown_is_open(w->bar) || bar_dropdown_owner(w->bar) != w)
        return;
    if (d->dd_tick_ms <= 0) return;
    if (d->dd_drag_item >= 0) {
        bar_dropdown_set_next_tick(w->bar, now_ms + d->dd_tick_ms);
        return;
    }
    LwCallStatus st = lw_call_hook(d, "dropdown_tick", 0, true, 1, false);
    if (st == LW_CALL_MISSING) {
        d->dd_tick_ms = 0;
        return;
    }
    if (st != LW_CALL_OK) {
        d->dd_tick_ms = 1000;
        bar_dropdown_set_next_tick(w->bar, now_ms + 1000);
        return;
    }
    lua_State *ls = lua_host()->L;
    long long next_ms = 1000;
    if (lua_isnumber(ls, -1)) {
        long long ret = (long long)lua_tointeger(ls, -1);
        if (ret <= 0) {
            next_ms = 0;
        } else {
            if (ret < 50) ret = 50;
            if (ret > 60000) ret = 60000;
            next_ms = ret;
        }
    } else if (lua_isboolean(ls, -1) && !lua_toboolean(ls, -1)) {
        next_ms = 0;
    }
    lua_pop(ls, 1);

    d->dd_tick_ms = next_ms;
    if (!d->broken && bar_dropdown_is_open(w->bar) &&
        bar_dropdown_owner(w->bar) == w && d->dd_drag_item < 0) {
        lw_refresh_open_dropdown_impl(d, false);
    }
    if (d->dd_tick_ms > 0 && bar_dropdown_is_open(w->bar) &&
        bar_dropdown_owner(w->bar) == w) {
        bar_dropdown_set_next_tick(w->bar, now_ms + d->dd_tick_ms);
    }
}

void lw_dd_close(Widget *w) {
    LuaWidgetData *d = w->data;
    if (!d) return;
    d->dd_hover = -1;
    d->dd_drag_item = -1;
    d->dd_scroll_y = 0;
    d->dd_stable_h = 0;
    d->dd_shrink_since = 0;
    d->dd_open_fresh = false;
    if (lua_host()->L) lua_gc(lua_host()->L, LUA_GCSTEP, 8);
}

void lw_dd_draw(struct Widget *w, cairo_t *cr, int width, int height) {
    LuaWidgetData *d = w->data;
    if (!d->has_dd) return;
    dd_draw_popup_bg(cr, width, height, bar_dd_bg_opacity(w->bar, w));
    lw_dd_clamp_scroll(d, height);

    PangoLayout *layout = bar_dd_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));

    cairo_save(cr);
    draw_rounded_rect(cr, 1, 1, width - 2, height - 2, DD_POPUP_RADIUS - 1);
    cairo_clip(cr);
    cairo_translate(cr, 0, -d->dd_scroll_y);

    if (!d->dd_interactive) {
        /* Legacy style: plain non-clickable rows. */
        int n = d->dd_nitems > 0 ? d->dd_nitems : 1;
        int line_h = (d->dd_content_h > height) ? 22 : (height / n);
        int y0 = (d->dd_content_h > height) ? 6 : 0;
        for (int i = 0; i < d->dd_nitems; i++)
            draw_text(cr, layout, d->dd_items[i].label, 10, y0 + i * line_h,
                      width - 20, line_h, "@dd_text", false);
        cairo_restore(cr);
        if (d->dd_content_h > height)
            dd_draw_scrollbar(cr, width - 5.5, DD_PAD, height - DD_PAD * 2,
                              d->dd_scroll_y, d->dd_content_h, height);
        return;
    }

    if (d->dd_title[0]) {
        draw_text(cr, layout, d->dd_title, DD_PAD + 2, DD_PAD - 4,
                  width - DD_PAD * 2 - 4, LUA_DD_TITLE_H,
                  d->dd_ncards > 0 ? "@dd_header" : "@accent", false);
    }

    if (d->dd_ncards > 0) {
        for (int i = 0; i < d->dd_ncards; i++) {
            const LuaDDCard *c = &d->dd_cards[i];
            dd_draw_card(cr, c->x, c->y, c->w, c->h);
            if (c->title[0])
                dd_draw_card_title(cr, layout, c->title,
                                   c->x + DD_CARD_PAD, c->y + DD_CARD_PAD_Y,
                                   c->w - DD_CARD_PAD * 2);
        }
    } else if (d->dd_nitems > 0) {
        int top = d->dd_items[0].ry - DD_CARD_PAD_Y;
        const LuaDDItem *last = &d->dd_items[d->dd_nitems - 1];
        int bot = last->ry + last->rh + DD_CARD_PAD_Y;
        dd_draw_card(cr, DD_PAD, top, width - DD_PAD * 2, bot - top);
    }

    for (int i = 0; i < d->dd_nitems; i++) {
        const LuaDDItem *it = &d->dd_items[i];
        int ix = 0, iw = 0;
        lw_dd_item_rect(d, it, &ix, &iw);

        switch (it->kind) {
        case LUA_DD_SEP:
            dd_draw_sep(cr, ix, it->ry + it->rh * 0.5, iw);
            break;

        case LUA_DD_HEADER:
            draw_text(cr, layout, it->label, ix, it->ry, iw, it->rh,
                      "@dd_header", false);
            break;

        case LUA_DD_ROW: {
            bool hov = (!it->disabled && it->ref != LUA_NOREF &&
                        d->dd_hover == ((i << 4) | 0));
            if (hov) {
                dd_draw_hover_rect(cr, ix - 4, it->ry + 1, iw + 8, it->rh - 2,
                                   6.0);
            } else if (it->danger && it->active) {
                double r, g, b, a;
                if (parse_color("@danger_bg", &r, &g, &b, &a) && a > 0.0) {
                    cairo_set_source_rgba(cr, r, g, b, a);
                    draw_rounded_rect(cr, ix - 4, it->ry + 1, iw + 8,
                                      it->rh - 2, 6.0);
                    cairo_fill(cr);
                }
            }
            const char *fg = it->danger ? "@danger"
                           : it->active ? "@accent"
                           : (it->disabled || it->muted) ? "@dd_text_dim"
                                                         : "@dd_text";
            int vw = 0;
            if (it->value_text[0]) {
                vw = lw_dd_measure_text(layout, it->value_text);
                if (vw > iw / 2) vw = iw / 2;
            }
            int tx = ix;
            int tw = iw - (vw > 0 ? vw + 8 : 0);
            if (it->icon[0] && icon_named(it->icon, 16)) {
                int isz = 16;
                icon_draw(cr, it->icon, isz, ix,
                          it->ry + (it->rh - isz) / 2, fg);
                tx += isz + 8;
                tw -= isz + 8;
            }
            if (tw > 0)
                draw_text_ex(cr, layout, it->label, tx, it->ry, tw, it->rh,
                             fg, false, it->markup);
            if (vw > 0)
                draw_text_ex(cr, layout, it->value_text, ix + iw - vw, it->ry,
                             vw, it->rh, "@dd_text_dim", false, it->markup);
            break;
        }

        case LUA_DD_SPARKLINE: {
            int sy = it->ry + 3;
            int sh = it->spark_h > 0 ? it->spark_h : 36;
            if (it->label[0] || it->value_text[0]) {
                int vw = it->value_text[0]
                             ? lw_dd_measure_text(layout, it->value_text)
                             : 0;
                if (vw > iw / 2) vw = iw / 2;
                int lw = iw - (vw > 0 ? vw + 6 : 0);
                if (it->label[0] && lw > 0)
                    draw_text_ex(cr, layout, it->label, ix, it->ry + 2, lw, 18,
                                 "@dd_text", false, it->markup);
                if (it->value_text[0] && vw > 0)
                    draw_text_ex(cr, layout, it->value_text, ix + iw - vw,
                                 it->ry + 2, vw, 18, "@dd_text_dim", false,
                                 it->markup);
                sy = it->ry + 20;
            }
            if (it->spark_n > 0) {
                draw_sparkline(cr, ix, sy, iw, sh,
                               it->spark_vals, it->spark_n,
                               it->spark_has_range ? it->min_v : 0.0,
                               it->spark_has_range ? it->max_v : 0.0,
                               it->spark_color[0] ? it->spark_color : "@accent",
                               true);
            }
            break;
        }

        case LUA_DD_SLIDER: {
            bool dragging = (d->dd_drag_item == i);
            double val = dragging ? d->dd_drag_val : it->value;
            double mark = it->has_mark ? it->mark_v : it->max_v;
            char vtxt[64];
            size_t vlen = strlen(it->value_text);
            if (dragging &&
                ((vlen > 0 && it->value_text[vlen - 1] == '%') ||
                 (vlen == 0 && it->min_v == 0.0 &&
                  (it->max_v == 100.0 || it->max_v == 150.0)))) {
                snprintf(vtxt, sizeof(vtxt), "%.0f%%", val);
            } else {
                snprintf(vtxt, sizeof(vtxt), "%s", it->value_text);
            }
            const char *vcol = (it->warn_above && it->has_mark &&
                                val > it->mark_v)
                                   ? "@warn"
                                   : "@dd_text_dim";
            if (it->label[0]) {
                int vw = vtxt[0] ? lw_dd_measure_text(layout, vtxt) : 0;
                if (vw > iw / 2) vw = iw / 2;
                int lw = iw - (vw > 0 ? vw + 6 : 0);
                if (lw > 0)
                    draw_text(cr, layout, it->label, ix, it->ry + 2, lw, 18,
                              it->disabled ? "@dd_text_dim" : "@dd_text",
                              false);
                if (vw > 0)
                    draw_text(cr, layout, vtxt, ix + iw - vw, it->ry + 2,
                              vw, 18, vcol, false);
            }
            if (it->mute_w > 0) {
                bool mhov = (!it->disabled && d->dd_hover == ((i << 4) | 1));
                int isz = 14;
                bool has_ico = it->icon[0] && icon_named(it->icon, isz);
                dd_draw_button(cr, layout, it->mute_x, it->mute_y,
                               it->mute_w, it->mute_h,
                               has_ico ? NULL : (it->muted ? "X" : "M"),
                               false, it->muted, mhov);
                if (has_ico) {
                    icon_draw(cr, it->icon, isz,
                              it->mute_x + (it->mute_w - isz) / 2,
                              it->mute_y + (it->mute_h - isz) / 2,
                              it->muted ? "@danger" : "@dd_text");
                }
            } else if (it->icon[0] && icon_named(it->icon, 16)) {
                int ctrl_y = it->label[0] ? (it->ry + 20) : it->ry;
                int ctrl_h = it->label[0] ? 26 : 28;
                icon_draw(cr, it->icon, 16, ix,
                          ctrl_y + (ctrl_h - 16) / 2,
                          it->muted ? "@dd_text_dim" : "@dd_text");
            }
            if (it->track_w > 0) {
                bool shov = (!it->disabled && d->dd_hover == ((i << 4) | 3));
                if (it->disabled) cairo_push_group(cr);
                dd_draw_slider(cr, it->track_x, it->track_y,
                               it->track_w, it->track_h,
                               val, it->min_v, it->max_v, mark,
                               it->warn_above, shov, dragging);
                if (it->disabled) {
                    cairo_pop_group_to_source(cr);
                    cairo_paint_with_alpha(cr, 0.45);
                }
            }
            if (it->act_w > 0) {
                bool ahov = (!it->disabled && d->dd_hover == ((i << 4) | 2));
                dd_draw_button(cr, layout, it->act_x, it->act_y,
                               it->act_w, it->act_h,
                               it->action_label[0] ? it->action_label : "...",
                               it->action_active, false, ahov);
            } else if (!it->label[0] && vtxt[0]) {
                draw_text(cr, layout, vtxt, ix + iw - 40, it->ry, 40, it->rh,
                          vcol, false);
            }
            break;
        }

        case LUA_DD_IMAGE: {
            bool ihov = (!it->disabled && it->ref != LUA_NOREF &&
                         d->dd_hover == ((i << 4) | 0));
            if (ihov) {
                dd_draw_hover_rect(cr, ix - 4, it->ry + 1, iw + 8, it->rh - 2,
                                   6.0);
            }
            int sz = it->image_size;
            if (sz < LUA_DD_IMAGE_MIN) sz = LUA_DD_IMAGE_DEF;
            if (sz > LUA_DD_IMAGE_MAX) sz = LUA_DD_IMAGE_MAX;
            int img_x = ix;
            int img_y = it->ry + (it->rh - sz) / 2;
            cairo_surface_t *sur = (it->image_uri && it->image_uri[0])
                ? art_cache_get(it->image_uri, sz, sz, lw_art_ready, d)
                : NULL;
            if (sur) {
                cairo_save(cr);
                draw_rounded_rect(cr, img_x, img_y, sz, sz, 6.0);
                cairo_clip(cr);
                render_icon_fit(cr, sur, img_x, img_y, sz, sz);
                cairo_restore(cr);
                draw_rounded_rect_stroke(cr, img_x, img_y, sz, sz, 6.0, 1.0,
                                         "@card_border", OPACITY_UNSET);
                cairo_surface_destroy(sur);
            } else {
                double r, g, b, a;
                if (parse_color("@dd_track", &r, &g, &b, &a) && a > 0.0) {
                    cairo_set_source_rgba(cr, r, g, b, a);
                    draw_rounded_rect(cr, img_x, img_y, sz, sz, 6.0);
                    cairo_fill(cr);
                }
                draw_rounded_rect_stroke(cr, img_x, img_y, sz, sz, 6.0, 1.0,
                                         "@card_border", OPACITY_UNSET);
                int isz = sz >= 48 ? 24 : 18;
                if (it->icon[0] && icon_named(it->icon, isz)) {
                    icon_draw(cr, it->icon, isz, img_x + (sz - isz) / 2,
                              img_y + (sz - isz) / 2, "@dd_text_dim");
                } else if (icon_named("play", isz)) {
                    icon_draw(cr, "play", isz, img_x + (sz - isz) / 2,
                              img_y + (sz - isz) / 2, "@dd_text_dim");
                } else {
                    draw_text(cr, layout, "\xe2\x99\xaa", img_x, img_y,
                              sz, sz, "@dd_text_dim", true);
                }
            }
            int tx = img_x + sz + 12;
            int tw = ix + iw - tx;
            if (tw > 0) {
                if (it->label[0] && it->subtitle[0]) {
                    draw_text(cr, layout, it->label, tx,
                              img_y + sz / 2 - 18, tw, 18, "@dd_text", false);
                    draw_text(cr, layout, it->subtitle, tx,
                              img_y + sz / 2 + 1, tw, 17, "@dd_text_dim",
                              false);
                } else if (it->label[0]) {
                    draw_text(cr, layout, it->label, tx, img_y, tw, sz,
                              "@dd_text", false);
                } else if (it->subtitle[0]) {
                    draw_text(cr, layout, it->subtitle, tx, img_y, tw, sz,
                              "@dd_text_dim", false);
                }
            }
            break;
        }

        case LUA_DD_ACTION_ROW:
            for (int b = 0; b < it->nbuttons && b < LUA_DD_BTN_MAX; b++) {
                const LuaDDButton *btn = &it->buttons[b];
                if (btn->rw <= 0 || btn->rh <= 0) continue;
                bool bhov = (!btn->disabled && btn->ref != LUA_NOREF &&
                             d->dd_hover == ((i << 4) | (4 + b)));
                int isz = 16;
                bool has_ico = btn->icon[0] && icon_named(btn->icon, isz);
                if (btn->disabled) cairo_push_group(cr);
                dd_draw_button(cr, layout, btn->rx, btn->ry, btn->rw, btn->rh,
                               has_ico ? NULL : btn->label,
                               btn->active, btn->danger, bhov);
                if (has_ico) {
                    const char *fg = btn->danger
                                         ? (btn->active ? "@sel_fg" : "@danger")
                                     : btn->active ? "@sel_fg"
                                                   : "@dd_text";
                    if (btn->label[0]) {
                        int lw = lw_dd_measure_text(layout, btn->label);
                        int tot = isz + 5 + lw;
                        int sx = btn->rx + (btn->rw - tot) / 2;
                        if (sx < btn->rx + 4) sx = btn->rx + 4;
                        icon_draw(cr, btn->icon, isz, sx,
                                  btn->ry + (btn->rh - isz) / 2, fg);
                        int ltw = btn->rx + btn->rw - (sx + isz + 5) - 2;
                        if (ltw > 0)
                            draw_text(cr, layout, btn->label, sx + isz + 5,
                                      btn->ry, ltw, btn->rh, fg, false);
                    } else {
                        icon_draw(cr, btn->icon, isz,
                                  btn->rx + (btn->rw - isz) / 2,
                                  btn->ry + (btn->rh - isz) / 2, fg);
                    }
                }
                if (btn->disabled) {
                    cairo_pop_group_to_source(cr);
                    cairo_paint_with_alpha(cr, 0.45);
                }
            }
            break;
        }
    }

    cairo_restore(cr);
    if (d->dd_content_h > height)
        dd_draw_scrollbar(cr, width - 5.5, DD_PAD, height - DD_PAD * 2,
                          d->dd_scroll_y, d->dd_content_h, height);
}

static void lw_dd_ensure_visible(LuaWidgetData *d, int hover_id) {
    if (!d || hover_id < 0) return;
    int idx = hover_id >> 4;
    if (idx < 0 || idx >= d->dd_nitems) return;
    int view_h = lw_dd_view_h(d);
    if (view_h <= 0 || d->dd_content_h <= view_h) {
        d->dd_scroll_y = 0;
        return;
    }
    const LuaDDItem *it = &d->dd_items[idx];
    int y0 = it->ry;
    int y1 = it->ry + it->rh;
    if (y0 - DD_PAD < d->dd_scroll_y)
        d->dd_scroll_y = y0 - DD_PAD;
    else if (y1 + DD_PAD > d->dd_scroll_y + view_h)
        d->dd_scroll_y = y1 + DD_PAD - view_h;
    lw_dd_clamp_scroll(d, view_h);
}

static bool lw_dd_target_valid(const LuaWidgetData *d, int hid,
                               LuaDDItemKind expected_kind) {
    if (!d || !d->has_dd || !d->dd_interactive || hid < 0) return false;
    int idx = hid >> 4;
    int sub = hid & 0xf;
    if (idx < 0 || idx >= d->dd_nitems) return false;
    const LuaDDItem *it = &d->dd_items[idx];
    if (it->kind != expected_kind || it->disabled) return false;
    switch (it->kind) {
    case LUA_DD_ROW:
    case LUA_DD_IMAGE:
        return sub == 0 && it->ref != LUA_NOREF;
    case LUA_DD_SLIDER:
        if (sub == 1) return it->mute_w > 0 && it->mute_ref != LUA_NOREF;
        if (sub == 2) return it->act_w > 0 && it->action_ref != LUA_NOREF;
        if (sub == 3) return it->track_w > 0;
        return false;
    case LUA_DD_ACTION_ROW: {
        int b = sub - 4;
        return b >= 0 && b < it->nbuttons && b < LUA_DD_BTN_MAX &&
               !it->buttons[b].disabled && it->buttons[b].ref != LUA_NOREF;
    }
    default:
        return false;
    }
}

static void lw_dd_restore_focus(LuaWidgetData *d, int saved_hover,
                                LuaDDItemKind saved_kind) {
    if (lw_dd_target_valid(d, saved_hover, saved_kind)) {
        d->dd_hover = saved_hover;
        lw_dd_ensure_visible(d, saved_hover);
    }
}

/* Collect navigable hover ids for item `idx` using the exact same encoding as
 * lw_dd_hit(): (idx << 4) | subctrl. */
static int lw_dd_item_targets(const LuaDDItem *it, int idx,
                              int out[LUA_DD_BTN_MAX]) {
    if (!it || it->disabled) return 0;
    switch (it->kind) {
    case LUA_DD_ROW:
    case LUA_DD_IMAGE:
        if (it->ref == LUA_NOREF) return 0;
        out[0] = (idx << 4) | 0;
        return 1;
    case LUA_DD_SLIDER:
        if (it->track_w > 0) {
            out[0] = (idx << 4) | 3;
            return 1;
        }
        return 0;
    case LUA_DD_ACTION_ROW: {
        int n = 0;
        for (int b = 0; b < it->nbuttons && b < LUA_DD_BTN_MAX; b++) {
            if (!it->buttons[b].disabled && it->buttons[b].ref != LUA_NOREF)
                out[n++] = (idx << 4) | (4 + b);
        }
        return n;
    }
    default:
        return 0;
    }
}

/* Step focus forward (dir > 0) or backward (dir < 0) across navigable items,
 * wrapping around at both ends. */
static int lw_dd_nav_step(const LuaWidgetData *d, int cur_hover, int dir) {
    int cur = cur_hover;
    if (cur >= 0) {
        int cidx = cur >> 4;
        int csub = cur & 0xf;
        if (cidx >= 0 && cidx < d->dd_nitems &&
            d->dd_items[cidx].kind == LUA_DD_SLIDER &&
            (csub == 1 || csub == 2) && d->dd_items[cidx].track_w > 0) {
            cur = (cidx << 4) | 3;
        }
    }

    int first = -1, last = -1;
    int prev = -1, prev_before = -1, next_after = -1;
    bool found = false;

    for (int i = 0; i < d->dd_nitems; i++) {
        int targets[LUA_DD_BTN_MAX];
        int nt = lw_dd_item_targets(&d->dd_items[i], i, targets);
        for (int t = 0; t < nt; t++) {
            int id = targets[t];
            if (first < 0) first = id;
            if (found && next_after < 0) next_after = id;
            if (id == cur) {
                found = true;
                prev_before = prev;
            }
            prev = id;
            last = id;
        }
    }

    if (first < 0) return -1;
    if (!found) return dir > 0 ? first : last;
    if (dir > 0) return next_after >= 0 ? next_after : first;
    return prev_before >= 0 ? prev_before : last;
}

static void lw_dd_invoke_action(struct Widget *w, LuaWidgetData *d, int ref,
                                int restore_hover, LuaDDItemKind restore_kind) {
    if (ref == LUA_NOREF) return;
    lw_invoke_ref(d, ref, "dropdown callback", true);
    if (!d->broken) refresh_text(d);
    if (w->bar) bar_redraw(w->bar);
    if (!d->broken && w->bar && bar_dropdown_is_open(w->bar) &&
        bar_dropdown_owner(w->bar) == w) {
        lw_refresh_open_dropdown(d);
        if (restore_hover >= 0)
            lw_dd_restore_focus(d, restore_hover, restore_kind);
    }
}

bool lw_dd_key(struct Widget *w, uint32_t key, uint32_t state,
               const char *utf8, uint32_t sym, uint32_t mods) {
    (void)utf8;
    (void)sym;
    if (!w || !w->data) return false;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return false;
    if (mods & (WL_MOD_CTRL | WL_MOD_ALT | WL_MOD_SUPER)) return false;

    LuaWidgetData *d = w->data;
    if (!d->has_dd || !d->dd_interactive || d->broken || !lua_host()->L)
        return false;

    /* Next navigable target: Down / j / Tab */
    if (key == KEY_DOWN || key == KEY_J ||
        (key == KEY_TAB && !(mods & WL_MOD_SHIFT))) {
        int next = lw_dd_nav_step(d, d->dd_hover, +1);
        if (next >= 0) {
            d->dd_hover = next;
            lw_dd_ensure_visible(d, next);
        }
        return true;
    }

    /* Previous navigable target: Up / k / Shift+Tab */
    if (key == KEY_UP || key == KEY_K ||
        (key == KEY_TAB && (mods & WL_MOD_SHIFT))) {
        int prev = lw_dd_nav_step(d, d->dd_hover, -1);
        if (prev >= 0) {
            d->dd_hover = prev;
            lw_dd_ensure_visible(d, prev);
        }
        return true;
    }

    if (d->dd_hover < 0) return false;
    int idx = d->dd_hover >> 4;
    int sub = d->dd_hover & 0xf;
    if (idx < 0 || idx >= d->dd_nitems) return false;
    LuaDDItem *it = &d->dd_items[idx];

    /* Left / h / Right / l: adjust focused slider or move within action_row */
    if (key == KEY_LEFT || key == KEY_H || key == KEY_RIGHT || key == KEY_L) {
        int dir = (key == KEY_RIGHT || key == KEY_L) ? 1 : -1;
        if (it->kind == LUA_DD_SLIDER && !it->disabled) {
            double range = it->max_v - it->min_v;
            if (range <= 0.0) return true;
            double step = 0.05 * range;
            if (range >= 20.0 && step < 1.0) step = 1.0;
            double val = it->value + dir * step;
            if (val < it->min_v) val = it->min_v;
            if (val > it->max_v) val = it->max_v;
            it->value = val;
            int saved_hover = (idx << 4) | 3;
            d->dd_hover = saved_hover;
            if (it->change_ref != LUA_NOREF) {
                int cref = it->change_ref;
                lw_invoke_slider_ref(d, cref, val, "slider on_change", false);
            }
            if (!d->broken && idx < d->dd_nitems &&
                d->dd_items[idx].kind == LUA_DD_SLIDER &&
                d->dd_items[idx].ref != LUA_NOREF) {
                int ref = d->dd_items[idx].ref;
                lw_invoke_slider_ref(d, ref, val, "slider on_commit", true);
            }
            if (!d->broken) refresh_text(d);
            if (w->bar) bar_redraw(w->bar);
            if (!d->broken && w->bar && bar_dropdown_is_open(w->bar) &&
                bar_dropdown_owner(w->bar) == w) {
                lw_refresh_open_dropdown(d);
                lw_dd_restore_focus(d, saved_hover, LUA_DD_SLIDER);
            }
            return true;
        }
        if (it->kind == LUA_DD_ACTION_ROW) {
            int nb = it->nbuttons;
            if (nb > LUA_DD_BTN_MAX) nb = LUA_DD_BTN_MAX;
            if (nb > 0) {
                int cur_b = (sub >= 4 && sub - 4 < nb) ? (sub - 4) : -1;
                int start = (cur_b >= 0) ? cur_b : (dir > 0 ? nb - 1 : 0);
                for (int step = 1; step <= nb; step++) {
                    int b = (start + dir * step + nb) % nb;
                    if (!it->buttons[b].disabled &&
                        it->buttons[b].ref != LUA_NOREF) {
                        d->dd_hover = (idx << 4) | (4 + b);
                        break;
                    }
                }
            }
            return true;
        }
        return false;
    }

    /* Enter / Space: activate focused row, action_row button, or slider mute */
    if (key == KEY_ENTER || key == KEY_KPENTER || key == KEY_SPACE) {
        int ref = LUA_NOREF;
        LuaDDItemKind kind = it->kind;
        if ((kind == LUA_DD_ROW || kind == LUA_DD_IMAGE) && !it->disabled) {
            ref = it->ref;
        } else if (kind == LUA_DD_ACTION_ROW) {
            int b = sub - 4;
            if (b >= 0 && b < it->nbuttons && b < LUA_DD_BTN_MAX &&
                !it->buttons[b].disabled) {
                ref = it->buttons[b].ref;
            }
        } else if (kind == LUA_DD_SLIDER && !it->disabled) {
            if (sub == 2 && it->action_ref != LUA_NOREF)
                ref = it->action_ref;
            else if (it->mute_ref != LUA_NOREF)
                ref = it->mute_ref;
        }
        if (ref != LUA_NOREF)
            lw_dd_invoke_action(w, d, ref, d->dd_hover, kind);
        return true;
    }

    /* m: toggle mute on focused slider */
    if (key == KEY_M) {
        if (it->kind == LUA_DD_SLIDER && !it->disabled &&
            it->mute_ref != LUA_NOREF) {
            lw_dd_invoke_action(w, d, it->mute_ref, d->dd_hover, LUA_DD_SLIDER);
            return true;
        }
        return false;
    }

    return false;
}

bool lw_dd_click(struct Widget *w, uint32_t button, int x, int y) {
    LuaWidgetData *d = w->data;
    if (button != 0x110u) return true;
    if (!d->has_dd || !d->dd_interactive || d->broken || !lua_host()->L)
        return true;

    int hid = lw_dd_hit(d, x, y);
    if (hid < 0) return true;
    int idx = hid >> 4;
    int sub = hid & 0xf;
    if (idx < 0 || idx >= d->dd_nitems) return true;
    LuaDDItem *it = &d->dd_items[idx];

    if (sub == 3 && it->kind == LUA_DD_SLIDER) {
        double val = lw_slider_val_at(it, x);
        d->dd_drag_item = idx;
        d->dd_drag_val = val;
        it->value = val;
        d->dd_drag_last_ms = render_now_ms();
        d->dd_hover = hid;
        if (it->change_ref != LUA_NOREF) {
            int cref = it->change_ref;
            lw_invoke_slider_ref(d, cref, val, "slider on_change", false);
        }
        return true;
    }

    int ref = LUA_NOREF;
    if (sub == 0) ref = it->ref;
    else if (sub == 1) ref = it->mute_ref;
    else if (sub == 2) ref = it->action_ref;
    else if (sub >= 4 && sub - 4 < it->nbuttons) ref = it->buttons[sub - 4].ref;
    if (ref == LUA_NOREF) return true;

    lw_dd_invoke_action(w, d, ref, -1, LUA_DD_ROW);
    return true;
}

void lw_dd_release(struct Widget *w, uint32_t button, int x, int y) {
    (void)button;
    (void)y;
    LuaWidgetData *d = w->data;
    if (!d || d->dd_drag_item < 0) return;
    int idx = d->dd_drag_item;
    d->dd_drag_item = -1;
    if (idx < d->dd_nitems && d->dd_items[idx].kind == LUA_DD_SLIDER &&
        !d->broken && lua_host()->L) {
        LuaDDItem *it = &d->dd_items[idx];
        double val = lw_slider_val_at(it, x);
        d->dd_drag_val = val;
        it->value = val;
        int ref = it->ref;
        if (ref != LUA_NOREF)
            lw_invoke_slider_ref(d, ref, val, "slider on_commit", true);
        if (!d->broken) refresh_text(d);
        if (w->bar) bar_redraw(w->bar);
        if (!d->broken && w->bar && bar_dropdown_is_open(w->bar) &&
            bar_dropdown_owner(w->bar) == w) {
            lw_refresh_open_dropdown(d);
        }
    }
}


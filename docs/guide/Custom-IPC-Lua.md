# Custom IPC as Lua Widgets

mbar's built-in `taglist`, `taskbar`, `keyboard` widgets and the bundled
`lua:layout` module talk to MangoWM's IPC socket. When you run mbar on another
Wayland compositor — or want a widget driven by your own daemon or Unix socket —
you do not have to write a C backend: mbar's [Lua widget API](Lua-Widgets.md)
(`panel.watch`, `panel.exec`, `panel.exec_async`, `M.click`, `M.scroll`,
`M.dropdown`, and `mbar.publish` / `mbar.subscribe`) is enough to build full,
event-driven replacements in Lua.

This page walks through five complete, copy-pasteable Lua widgets saved under
`~/.config/mbar/widgets/` (the default `[lua] dir`):

1. **[Workspaces / Tags](#1-workspaces--tags-ipc_workspaceslua)** (`lua:ipc_workspaces`)
2. **[Taskbar / Window Switcher](#2-taskbar--window-switcher-ipc_taskbarlua)** (`lua:ipc_taskbar`)
3. **[Window Layout Switcher](#3-window-layout-switcher-ipc_layoutlua)** (`lua:ipc_layout`)
4. **[Keyboard Layout Indicator & Switcher](#4-keyboard-layout-ipc_keyboardlua)** (`lua:ipc_keyboard`)
5. **[Custom IPC Tray](#5-custom-ipc-tray-ipc_traylua)** (`lua:ipc_tray`)

The compositor examples target **Hyprland** (`hyprctl` + event socket via
`socat`), and the custom tray example targets **D-Bus** (`gdbus`, with hooks for
any custom IPC command). See [Sharing one event socket](#sharing-one-event-socket-mbarpublish--mbarsubscribe)
to consolidate multiple watchers onto the StateBus, and
[Porting to Sway, Niri, or River](#porting-to-sway-niri-or-river) for the
equivalent commands on other compositors.

## Prerequisites

- **Hyprland examples:** `hyprctl`, `jq`, and `socat` (for live push events on
  `$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock`). Without
  `socat`, each widget still works via its `M.tick_ms()` fallback.
- **Custom tray example:** `gdbus` (part of GLib, usually already installed) —
  or any CLI tool/script that prints your tray items.
  Note that mbar's built-in `tray` widget is already compositor-independent
  (StatusNotifierItem over D-Bus; see [Tray](Tray.md)). Use `ipc_tray.lua` when
  you want custom filtering, a custom daemon, or scriptable menu entries.

Put each snippet in `~/.config/mbar/widgets/<name>.lua`, add `"lua:<name>"` to
a bar in `config.toml`, and reload with `kill -HUP "$(pidof mbar)"`.

---

## 1. Workspaces / Tags (`ipc_workspaces.lua`)

Shows active and occupied Hyprland workspaces on the bar (`[1] 2 3`), cycles on
left click or mouse wheel, and opens a workspace picker on right click.

Save as `~/.config/mbar/widgets/ipc_workspaces.lua`:

```lua
-- ipc_workspaces.lua — Hyprland workspace/tag bar widget via custom IPC.
local M = {}

local workspaces = {}
local active_id = nil
local dirty = true

local function sh_quote(s)
    return "'" .. tostring(s):gsub("'", "'\\''") .. "'"
end

local function refresh()
    dirty = false
    local act = panel.exec("hyprctl -j activeworkspace | jq -r '.id // empty'")
    active_id = tonumber(act)

    local out = panel.exec(
        "hyprctl -j workspaces | jq -r 'sort_by(.id)[] | select(.id > 0) | \"\\(.id)\\t\\(.name)\\t\\(.windows)\"'"
    )
    workspaces = {}
    if not out or out == "" then return end
    for line in out:gmatch("[^\n]+") do
        local id, name, wins = line:match("^(%-?%d+)\t([^\t]*)\t(%d+)$")
        if id then
            workspaces[#workspaces + 1] = {
                id = tonumber(id),
                name = (name ~= "" and name) or id,
                windows = tonumber(wins) or 0,
            }
        end
    end
end

local function switch_ws(target)
    panel.exec_async("hyprctl dispatch workspace " .. sh_quote(target), function()
        dirty = true
    end)
end

function M.init(opts)
    refresh()
    if panel and panel.watch then
        local cmd =
            'socat -u "UNIX-CONNECT:$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock" - 2>/dev/null'
        panel.watch(cmd, function(line)
            if line:match("^workspace>>") or line:match("^focusedmon>>")
                or line:match("^createworkspace>>")
                or line:match("^destroyworkspace>>") or line:match("^movewindow>>") then
                dirty = true
            end
        end)
    end
end

function M.text(opts)
    if dirty then refresh() end
    if #workspaces == 0 then return opts.empty or "-" end
    local parts = {}
    for _, ws in ipairs(workspaces) do
        if ws.id == active_id then
            parts[#parts + 1] = "[" .. ws.name .. "]"
        else
            parts[#parts + 1] = ws.name
        end
    end
    return table.concat(parts, " ")
end

function M.tick_ms() return 3000 end

function M.click(button, _x, _y, opts)
    if button == panel.BTN_LEFT then
        switch_ws("e+1")
        return true
    end
    -- Right click returns false so mbar opens M.dropdown().
    return false
end

function M.scroll(delta, opts)
    if delta > 0 then
        switch_ws("e+1")
    elseif delta < 0 then
        switch_ws("e-1")
    end
end

function M.dropdown(opts)
    refresh()
    local items = {}
    for _, ws in ipairs(workspaces) do
        local mark = (ws.id == active_id) and "● " or "  "
        items[#items + 1] = {
            label = string.format("%sWorkspace %s (%d)", mark, ws.name, ws.windows),
            callback = function() switch_ws(tostring(ws.id)) end,
        }
    end
    items[#items + 1] = { sep = true }
    items[#items + 1] = {
        label = "+ Next empty workspace",
        callback = function() switch_ws("empty") end,
    }
    return { width = 230, title = "Workspaces", items = items }
end

return M
```

Config:

```toml
[widget.lua.ipc_workspaces]
padding = 8
fg = "#d4d4d4"
bg = "#2a2a2a"
bg_opacity = 80
```

---

## 2. Taskbar / Window Switcher (`ipc_taskbar.lua`)

Displays the active window title and total window count, scrolls through open
windows, and opens a clickable window switcher with a close action in the
drop-down.

Save as `~/.config/mbar/widgets/ipc_taskbar.lua`:

```lua
-- ipc_taskbar.lua — Hyprland active-window taskbar & switcher via custom IPC.
local M = {}

local active_title = ""
local active_addr = ""
local clients = {}
local dirty = true

local function sh_quote(s)
    return "'" .. tostring(s):gsub("'", "'\\''") .. "'"
end

local function truncate_utf8(s, max_chars)
    if not s or max_chars <= 0 then return "" end
    local count, byte_end = 0, #s
    local i = 1
    while i <= #s do
        local b = s:byte(i)
        local step = (b < 0x80) and 1 or (b < 0xE0) and 2 or (b < 0xF0) and 3 or 4
        count = count + 1
        if count > max_chars then
            return s:sub(1, i - 1) .. "…"
        end
        i = i + step
    end
    return s:sub(1, byte_end)
end

local function refresh()
    dirty = false
    local act = panel.exec(
        "hyprctl -j activewindow | jq -r '[.address // \"\", .title // \"\"] | @tsv'"
    )
    if act and act ~= "" then
        local addr, title = act:match("^([^\t]*)\t(.*)$")
        active_addr = addr or ""
        active_title = title or ""
    else
        active_addr, active_title = "", ""
    end

    local out = panel.exec(
        "hyprctl -j clients | jq -r '.[] | select(.mapped == true) | \"\\(.address)\\t\\(.workspace.id)\\t\\(.class)\\t\\(.title)\"'"
    )
    clients = {}
    if not out or out == "" then return end
    for line in out:gmatch("[^\n]+") do
        local addr, ws, cls, title = line:match("^([^\t]+)\t([^\t]+)\t([^\t]*)\t(.*)$")
        if addr then
            clients[#clients + 1] = {
                addr = addr,
                ws = ws,
                class = cls,
                title = (title ~= "" and title) or cls,
            }
        end
    end
end

function M.init(opts)
    refresh()
    if panel and panel.watch then
        local cmd =
            'socat -u "UNIX-CONNECT:$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock" - 2>/dev/null'
        panel.watch(cmd, function(line)
            if line:match("^activewindow>>") or line:match("^openwindow>>")
                or line:match("^closewindow>>") or line:match("^windowtitle>>") then
                dirty = true
            end
        end)
    end
end

function M.text(opts)
    if dirty then refresh() end
    local max_chars = tonumber(opts.max_chars) or 32
    if active_title == "" then
        return opts.empty or "Desktop"
    end
    local label = truncate_utf8(active_title, max_chars)
    if #clients > 1 then
        return string.format("%s (%d)", label, #clients)
    end
    return label
end

function M.icon(opts)
    if opts.show_icon == "true" or opts.show_icon == "1" then
        return opts.icon or "app"
    end
    return nil
end

function M.tick_ms() return 3000 end

function M.scroll(delta, opts)
    local cmd = (delta > 0) and "hyprctl dispatch cyclenext"
                             or "hyprctl dispatch cyclenext prev"
    panel.exec_async(cmd, function() dirty = true end)
end

function M.dropdown(opts)
    refresh()
    local items = {}
    for _, c in ipairs(clients) do
        local mark = (c.addr == active_addr) and "● " or "  "
        items[#items + 1] = {
            label = string.format("%s[%s] %s", mark, c.ws, truncate_utf8(c.title, 30)),
            callback = function()
                panel.exec_async(
                    "hyprctl dispatch focuswindow address:" .. sh_quote(c.addr),
                    function() dirty = true end
                )
            end,
        }
    end
    if #items == 0 then
        items[1] = { label = "No open windows" }
    else
        items[#items + 1] = { sep = true }
        items[#items + 1] = {
            label = "Close focused window",
            callback = function()
                panel.exec_async("hyprctl dispatch killactive", function() dirty = true end)
            end,
        }
    end
    return { width = 320, title = "Windows", items = items }
end

return M
```

Config:

```toml
[widget.lua.ipc_taskbar]
max_chars = 36
show_icon = true
padding = 8
```

---

## 3. Window Layout Switcher (`ipc_layout.lua`)

Reads Hyprland's active `general:layout`, cycles configured layouts on left
click or scroll, and provides a layout menu with mbar's bundled layout icons on
right click.

- Starting in **Hyprland 0.54**, `scrolling` is a built-in layout (you can add
  it directly to `layouts = "dwindle,master,scrolling"`).
- On **Hyprland 0.56+** (Lua config), use dot notation
  (`hyprctl -j getoption general.layout`) and `hyprctl eval` in place of
  `keyword`.
- External `hyprctl keyword general:layout …` changes do not emit
  `configreloaded>>` on `.socket2.sock`; the 5 s `M.tick_ms()` fallback picks
  them up automatically.

Save as `~/.config/mbar/widgets/ipc_layout.lua`:

```lua
-- ipc_layout.lua — Hyprland window layout switcher via custom IPC.
local M = {}

local LAYOUT_ICONS = {
    dwindle = "layout-dwindle",
    master = "layout-tile",
    scrolling = "layout-scroller",
}

local current = nil
local dirty = true

local function sh_quote(s)
    return "'" .. tostring(s):gsub("'", "'\\''") .. "'"
end

local function parse_layouts(opts)
    local raw = (opts and opts.layouts and opts.layouts ~= "") and opts.layouts
                or "dwindle,master"
    local list = {}
    for item in raw:gmatch("[^,]+") do
        local t = item:match("^%s*(.-)%s*$")
        if t ~= "" then list[#list + 1] = t end
    end
    return (#list > 0) and list or { "dwindle", "master" }
end

local function refresh()
    dirty = false
    local out = panel.exec("hyprctl -j getoption general:layout | jq -r '.str // empty'")
    if out and out ~= "" then current = out end
end

local function set_layout(name)
    panel.exec_async("hyprctl keyword general:layout " .. sh_quote(name), function()
        current = name
        dirty = true
    end)
end

local function cycle(opts, step)
    local list = parse_layouts(opts)
    if dirty then refresh() end
    local idx = 0
    for i, name in ipairs(list) do
        if name == current then idx = i break end
    end
    local next_idx = (idx == 0) and ((step > 0) and 1 or #list)
                                or (((idx - 1 + step) % #list) + 1)
    set_layout(list[next_idx])
end

function M.init(opts)
    refresh()
    if panel and panel.watch then
        local cmd =
            'socat -u "UNIX-CONNECT:$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock" - 2>/dev/null'
        panel.watch(cmd, function(line)
            if line:match("^configreloaded>>") then dirty = true end
        end)
    end
end

function M.text(opts)
    if dirty then refresh() end
    if opts.icon_only == "true" or opts.icon_only == "1" then return "" end
    return current or "?"
end

function M.icon(opts)
    if opts.show_icon ~= "true" and opts.show_icon ~= "1"
        and opts.icon_only ~= "true" and opts.icon_only ~= "1" then
        return nil
    end
    return (current and LAYOUT_ICONS[current]) or "layout"
end

function M.tick_ms() return 5000 end

function M.click(button, _x, _y, opts)
    if button == panel.BTN_LEFT then
        cycle(opts, 1)
        return true
    end
    return false
end

function M.scroll(delta, opts)
    if delta ~= 0 then cycle(opts, delta > 0 and 1 or -1) end
end

function M.dropdown(opts)
    refresh()
    local list = parse_layouts(opts)
    local items = {}
    for _, name in ipairs(list) do
        local mark = (name == current) and "● " or "  "
        items[#items + 1] = {
            label = mark .. name,
            icon = LAYOUT_ICONS[name] or "layout",
            callback = function() set_layout(name) end,
        }
    end
    return { width = 180, title = "Layout", items = items }
end

return M
```

Config:

```toml
[widget.lua.ipc_layout]
layouts = "dwindle,master"
show_icon = true
padding = 6
```

---

## 4. Keyboard Layout (`ipc_keyboard.lua`)

Watches Hyprland's `activelayout>>` push events for instant updates, formats
`"English (US)"` to `"US"` (or shows the full string), cycles on left click or
wheel, and lists every configured XKB layout in the drop-down.

Save as `~/.config/mbar/widgets/ipc_keyboard.lua`:

```lua
-- ipc_keyboard.lua — Hyprland keyboard layout indicator & switcher.
local M = {}

local kb_name = nil
local active_keymap = ""
local layout_list = {}
local dirty = true

local function sh_quote(s)
    return "'" .. tostring(s):gsub("'", "'\\''") .. "'"
end

local function format_short(name)
    if not name or name == "" then return "--" end
    local paren = name:match("%(([^)]+)%)")
    if paren and paren ~= "" then return paren end
    local w = name:match("^%s*(%S+)") or name
    local tag = w:sub(1, 2)
    return tag:sub(1, 1):upper() .. tag:sub(2)
end

local function refresh(opts)
    dirty = false
    local out = panel.exec(
        "hyprctl -j devices | jq -r '(.keyboards | map(select(.main == true)) | .[0] // .keyboards[0]) | [(.name // \"\"), (.active_keymap // \"\"), (.layout // \"\")] | @tsv'"
    )
    if not out or out == "" then return end
    local dev, keymap, csv = out:match("^([^\t]*)\t([^\t]*)\t(.*)$")
    if opts and opts.device and opts.device ~= "" then
        kb_name = opts.device
    elseif dev and dev ~= "" then
        kb_name = dev
    end
    if keymap and keymap ~= "" then active_keymap = keymap end
    layout_list = {}
    for code in (csv or ""):gmatch("[^,]+") do
        local t = code:match("^%s*(.-)%s*$")
        if t ~= "" then layout_list[#layout_list + 1] = t end
    end
end

local function switch_layout(arg)
    local dev = kb_name or "current"
    panel.exec_async(
        "hyprctl switchxkblayout " .. sh_quote(dev) .. " " .. sh_quote(arg),
        function() dirty = true end
    )
end

function M.init(opts)
    refresh(opts)
    if panel and panel.watch then
        local cmd =
            'socat -u "UNIX-CONNECT:$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock" - 2>/dev/null'
        panel.watch(cmd, function(line)
            local dev, layout = line:match("^activelayout>>([^,]*),(.+)$")
            if layout then
                if not opts.device or opts.device == "" or opts.device == dev then
                    if dev ~= "" then kb_name = dev end
                    active_keymap = layout
                end
            end
        end)
    end
end

function M.text(opts)
    if dirty then refresh(opts) end
    if active_keymap == "" then return opts.unknown or "--" end
    if opts.format == "full" then return active_keymap end
    return format_short(active_keymap)
end

function M.icon(opts)
    if opts.show_icon == "true" or opts.show_icon == "1" then
        return opts.icon or "keyboard"
    end
    return nil
end

function M.tick_ms() return 5000 end

function M.click(button, _x, _y, opts)
    if button == panel.BTN_LEFT then
        switch_layout("next")
        return true
    end
    return false
end

function M.scroll(delta, opts)
    if delta > 0 then
        switch_layout("next")
    elseif delta < 0 then
        switch_layout("prev")
    end
end

function M.dropdown(opts)
    refresh(opts)
    local items = {}
    for i, code in ipairs(layout_list) do
        -- Hyprland's switchxkblayout uses 0-based layout indices.
        local idx = i - 1
        items[#items + 1] = {
            label = string.format("%d. %s", i, code),
            callback = function() switch_layout(tostring(idx)) end,
        }
    end
    if #items == 0 then
        items[1] = {
            label = "Next layout (" .. (active_keymap ~= "" and active_keymap or "--") .. ")",
            callback = function() switch_layout("next") end,
        }
    end
    return { width = 200, title = "Keyboard layout", items = items }
end

return M
```

Config:

```toml
[widget.lua.ipc_keyboard]
format = "short"    # "short" or "full"
show_icon = true
padding = 6
```

---

## 5. Custom IPC Tray (`ipc_tray.lua`)

mbar's built-in `tray` widget already works on any Wayland compositor (it is a
pure D-Bus StatusNotifierItem host). Use a Lua tray widget like the one below
when you want to drive tray entries from a custom IPC daemon, apply custom
filtering, or talk to `org.kde.StatusNotifierWatcher` directly from Lua.

This example queries `StatusNotifierWatcher` over D-Bus via `gdbus`, watches
item registration signals live, displays the active item count on the bar, and
activates items from the drop-down. To point it at your own IPC daemon instead,
replace `fetch_items()` and `activate_item()` (or pass custom `list_cmd` /
`activate_cmd` options).

Save as `~/.config/mbar/widgets/ipc_tray.lua`:

```lua
-- ipc_tray.lua — custom IPC / D-Bus StatusNotifier tray widget in Lua.
local M = {}

local items_cache = {}
local dirty = true

local function sh_quote(s)
    return "'" .. tostring(s):gsub("'", "'\\''") .. "'"
end

local function parse_gvariant_str(out)
    if not out then return nil end
    -- GVariant wraps strings in '...' normally, or "..." when the string
    -- contains an apostrophe.
    local q, val = out:match("<(['\"])(.-)%1>")
    if q then return val end
    return out:match("'([^']+)'") or out:match('"([^"]+)"')
end

local function fetch_sni_title(bus, path)
    local out = panel.exec(
        "gdbus call --session --dest " .. sh_quote(bus)
        .. " --object-path " .. sh_quote(path)
        .. " --method org.freedesktop.DBus.Properties.Get "
        .. "org.kde.StatusNotifierItem Title 2>/dev/null"
    )
    local title = parse_gvariant_str(out)
    if title and title ~= "" then return title end
    local id_out = panel.exec(
        "gdbus call --session --dest " .. sh_quote(bus)
        .. " --object-path " .. sh_quote(path)
        .. " --method org.freedesktop.DBus.Properties.Get "
        .. "org.kde.StatusNotifierItem Id 2>/dev/null"
    )
    local id = parse_gvariant_str(id_out)
    return (id and id ~= "" and id) or bus
end

local function fetch_items(opts)
    dirty = false
    items_cache = {}

    -- Custom IPC override: opts.list_cmd prints "id<TAB>label" per line.
    if opts and opts.list_cmd and opts.list_cmd ~= "" then
        local out = panel.exec(opts.list_cmd)
        if not out then return end
        for line in out:gmatch("[^\n]+") do
            local id, label = line:match("^([^\t]+)\t(.+)$")
            if id then
                items_cache[#items_cache + 1] = { id = id, label = label }
            end
        end
        return
    end

    -- Default: query org.kde.StatusNotifierWatcher over the session D-Bus.
    local raw = panel.exec(
        "gdbus call --session --dest org.kde.StatusNotifierWatcher "
        .. "--object-path /StatusNotifierWatcher "
        .. "--method org.freedesktop.DBus.Properties.Get "
        .. "org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems 2>/dev/null"
    )
    if not raw or raw == "" then return end
    for entry in raw:gmatch("'([^']+)'") do
        local bus, path = entry:match("^([^/]+)(/.+)$")
        if not bus then
            bus, path = entry, "/StatusNotifierItem"
        end
        items_cache[#items_cache + 1] = {
            id = entry,
            bus = bus,
            path = path,
            label = fetch_sni_title(bus, path),
        }
    end
end

local function activate_item(it, opts)
    if opts and opts.activate_cmd and opts.activate_cmd ~= "" then
        panel.exec_async(opts.activate_cmd .. " " .. sh_quote(it.id), function()
            dirty = true
        end)
        return
    end
    if not it.bus or not it.path then return end
    panel.exec_async(
        "gdbus call --session --dest " .. sh_quote(it.bus)
        .. " --object-path " .. sh_quote(it.path)
        .. " --method org.kde.StatusNotifierItem.Activate 0 0 2>/dev/null",
        function() dirty = true end
    )
end

function M.init(opts)
    fetch_items(opts)
    if panel and panel.watch then
        local watch_cmd = (opts and opts.watch_cmd and opts.watch_cmd ~= "")
            and opts.watch_cmd
            or "gdbus monitor --session --dest org.kde.StatusNotifierWatcher --object-path /StatusNotifierWatcher 2>/dev/null"
        panel.watch(watch_cmd, function(_line)
            dirty = true
        end)
    end
end

function M.text(opts)
    if dirty then fetch_items(opts) end
    if #items_cache == 0 then return opts.empty or "tray 0" end
    return string.format("tray %d", #items_cache)
end

function M.icon(opts)
    if opts.show_icon == "true" or opts.show_icon == "1" then
        return opts.icon or "app"
    end
    return nil
end

function M.tick_ms() return 5000 end

function M.dropdown(opts)
    fetch_items(opts)
    local rows = {}
    for _, it in ipairs(items_cache) do
        rows[#rows + 1] = {
            label = it.label,
            callback = function() activate_item(it, opts) end,
        }
    end
    if #rows == 0 then
        rows[1] = { label = "No tray items" }
    end
    return { width = 240, title = "Tray", items = rows }
end

return M
```

Config (D-Bus mode, or plug in any custom IPC daemon via `list_cmd` / `watch_cmd` / `activate_cmd`):

```toml
[widget.lua.ipc_tray]
show_icon = true
padding = 6
# Optional: point at your own IPC daemon instead of D-Bus SNI:
# list_cmd = "my-tray-ctl list"
# watch_cmd = "my-tray-ctl watch"
# activate_cmd = "my-tray-ctl activate"
```

---

## Sharing one event socket (`mbar.publish` / `mbar.subscribe`)

mbar already deduplicates identical `panel.watch(...)` commands into a single
OS subprocess automatically (all matching callbacks receive each line), so the
standalone widgets above do not open duplicate `socat` watchers. If you also
want to parse each event line once instead of re-matching it in every widget,
move `panel.watch(...)` into one module and fan out events over the Lua
StateBus (see [Lua Widgets](Lua-Widgets.md#state-bus-from-lua-mbarsubscribe--mbarpublish)):

```lua
-- Inside your primary watcher widget (e.g. ipc_workspaces.lua):
panel.watch(socat_cmd, function(line)
    local event, data = line:match("^([^>]+)>>(.*)$")
    if event then
        mbar.publish("hypr:" .. event, data)
    end
end)

-- Inside any other widget (e.g. ipc_keyboard.lua or ipc_taskbar.lua):
function M.init(opts)
    mbar.subscribe("hypr:activelayout", function(_topic, payload)
        local _dev, layout = (payload or ""):match("^([^,]*),(.+)$")
        if layout then active_keymap = layout end
    end)
end
```

After invoking matching `mbar.subscribe()` callbacks, mbar immediately calls
`M.text()` and redraws the bar when anything changed, so subscriber-only
widgets can return `0` from `M.tick_ms()`.

---

## Porting to Sway, Niri, or River

To adapt the five widgets to another compositor, swap the query, dispatch, and
watch commands:

| Feature | Hyprland | Sway | Niri | River |
|---|---|---|---|---|
| **Workspaces / Tags** | `hyprctl -j workspaces` / `dispatch workspace <id>` | `swaymsg -t get_workspaces` / `swaymsg workspace <name>` | `niri msg -j workspaces` / `niri msg action focus-workspace <idx>` | `river-bedload -print tags` / `riverctl set-focused-tags <mask>` |
| **Taskbar / Windows** | `hyprctl -j clients` / `dispatch focuswindow address:<addr>` | `swaymsg -t get_tree` / `swaymsg '[con_id=<id>] focus'` | `niri msg -j windows` / `niri msg action focus-window --id <id>` | `lswt -j` / `wlrctl toplevel focus app_id:<id>` (add `title:<title>` matchspec when multiple windows share an `app_id`) |
| **Layout** | `hyprctl -j getoption general:layout` / `keyword general:layout <name>` (0.56+: `getoption general.layout` / `eval`) | `swaymsg -t get_tree` / `swaymsg layout toggle split tabbed stacking` | `niri msg action switch-preset-column-width` | `riverctl send-layout-cmd rivertile "main-location <side>"` |
| **Keyboard layout** | `hyprctl -j devices` / `switchxkblayout <dev> next` | `swaymsg -t get_inputs` / `swaymsg input type:keyboard xkb_switch_layout next` | `niri msg -j keyboard-layouts` / `niri msg action switch-layout next` | No built-in query IPC (`riverctl keyboard-layout <layout>` sets the XKB keymap rather than querying it; use XKB `-options "grp:..."` or reload a single layout) |
| **Live event stream (`panel.watch`)** | `socat -u UNIX-CONNECT:$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock -` | `swaymsg -t subscribe -m '["workspace","window","input"]'` | `niri msg -j event-stream` | `river-bedload -watch focused` (or `ristate`) |
| **Tray** | Built-in `tray` (or `ipc_tray.lua` via `gdbus`) | Built-in `tray` (or `ipc_tray.lua`) | Built-in `tray` (or `ipc_tray.lua`) | Built-in `tray` (or `ipc_tray.lua`) |

---

## Putting it all together (`config.toml`)

```toml
[general]
font = "JetBrainsMono Nerd Font 12"
bg_opacity = 85

[lua]
dir = "~/.config/mbar/widgets"

[bar-1]
output = ""
position = "top"
height = 32
left = ["lua:ipc_workspaces", "lua:ipc_layout"]
center = ["lua:ipc_taskbar"]
right = ["lua:ipc_keyboard", "clock", "lua:ipc_tray"]

[widget.lua.ipc_workspaces]
padding = 8

[widget.lua.ipc_layout]
layouts = "dwindle,master"
show_icon = true

[widget.lua.ipc_taskbar]
max_chars = 36
show_icon = true

[widget.lua.ipc_keyboard]
format = "short"
show_icon = true

[widget.lua.ipc_tray]
show_icon = true
```

See also: [Lua Widgets](Lua-Widgets.md), [Backends](Backends.md),
[Configuration](Configuration.md), [Widgets and options](Widget-Options.md).

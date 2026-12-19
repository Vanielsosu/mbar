# hello.lua

Minimal example custom widget: shows a greeting and cycles through a small list
on left click. Useful as a starting point for your own module.


## Options

All options, defaults and shared host options are listed in
[Widget-Options](Widget-Options.md#hello).

## Display

One of the rotating greetings: `hello`, `привет`, `hola`, `salut`, `ciao`.
Tick interval 1000 ms; the greeting only changes on click.

## Interactions

- **Left click** — advance to the next greeting (wrapping) and log it through
  `panel.log`.
- **Right click** — returns `false`; the bar opens the drop-down.

## Dropdown

Informational lines, width 200: `hello` and `click to cycle`. Rows are not
clickable.

## Event-driven updates

None.

## Requirements

- None.

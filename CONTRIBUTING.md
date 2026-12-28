# Contributing to mbar

Before opening a pull request, please verify:

1. **Tests pass under sanitizers:** Run `make SANITIZE=1 test` (both C unit tests and `tests/lua/test_modules.lua`).
2. **No blocking forks in bundled Lua modules:** Avoid `panel.exec()` inside `M.text()`, `M.icon()`, or `M.dropdown()`. Use `panel.exec_async()` + `panel.watch()`, or direct cached `io.open()` reads for `sysfs` files.
3. **Keep architecture docs in sync:** Update `docs/ARCHITECTURE.md` and relevant `docs/guide/*.md` pages when adding or restructuring subsystems or widget options.
4. **Add regression coverage:** Include unit tests in `tests/test_unit.c` or `tests/lua/test_modules.lua` for new behavior and bug fixes.

Guidelines, quota-saving rules, and technical invariants for AI agents working on `logical-dock`.

## Token & Quota Discipline (STRICT — Read First)

This repo uses `codebase-memory-mcp` (`home-fb24m-Project-all_the_logical-logical-dock`, `home-fb24m-Project-all_the_logical-logical-toolkit`, `home-fb24m-Project-all_the_logical-logical-bar`).

### DO

- **Use the graph first:** Call `search_graph` → `trace_path` → `get_code_snippet` before opening any `.cpp` or `.hpp`.
- **Read only target ranges:** Use line ranges (`sed -n 'A,Bp'`) when inspecting code, especially in large files like `DockWindow.cpp` (~2900 lines) and `FolderPopup.cpp` (~1350 lines).
- **Check sources/headers directly:** Look in `../logical-toolkit/` (if present in workspace) or `/usr/include/logical-toolkit/` and targeted sections of `./TOOLKIT.md` (via `rg -n`) for API signatures.
- Read ./TOOLKIT.md once upfront when working with ltk:: / ltk::wayland:: / lcore:: APIs instead of guessing or probing binaries
- **Stay scoped:** Work on the exact bug/feature requested. Stop and ask before reading more than 3–4 files for a single issue.
- **Build & test once per logical edit:** `cmake --build build && ctest --test-dir build --output-on-failure`.

### DON'T

- **NO binary archaeology:** Never run `objdump`, `nm`, `readelf`, `strings`, `gdb`, or disassemble `.so`/`.a` binaries to inspect `logical-toolkit` or system libraries — read headers/sources instead. If sources are outside workspace, say so instead of guessing or disassembling.
- **NO whole-file dumps:** Do not read files longer than ~150 lines in full (especially `DockWindow.cpp`, `FolderPopup.cpp`, `ProgressTracker.cpp`).
- **NO blind re-reading:** Never re-read the same file or line range that is already in the current conversation context.
- **NO blind repo scans:** Do not start with `find`, `ls -la`, or broad `grep`/`rg` across the whole repo for structural questions when `codebase-memory-mcp` is available.
- **NO scope creep:** Do not inspect unrelated services (`ProgressTracker`, `IconTheme`, `TaskbarApps`, etc.) unless the task directly touches them.

---

## Project Overview

`logical-dock` is a C++20 Wayland bottom dock daemon (Hyprland / `wlr-layer-shell-unstable-v1`) built on **`logical-toolkit` v3.0.0** (`ltk::`, `ltk::wayland::`, `lcore::`).

- **Targets:** `logical_dock_core` (static lib), `logical-dock` (daemon), `logical-dock-tests` (unit + offscreen snapshots in `build/snapshots/`).
- **Single-threaded event loop:** `ltk::wayland::AppLoop` (`poll()`-based) driving Wayland, IPC, `inotify`, GLib/D-Bus bridge, and tick hooks.

## Repository Layout

- `src/main.cpp` — App wiring, `AppLoop`, `ForeignToplevelManager`, `GlibPollBridge`, IPC, tick hooks.
- `src/core/` — `ConfigManager` (`dock.json`, `system.json`, `colors.json`), `Types.hpp`, `UriUtils.hpp`.
- `src/services/` — `DesktopEntries`, `IconTheme` (async thumb worker via `eventfd`), `HyprlandClient`, `TaskbarApps`, `ProgressTracker`.
- `src/ui/` — `DockWindow` (dock pill, layout, DnD, drag overlay), `PreviewPopup`, `ContextMenu`, `FolderPopup`.
- `tests/test_dock.cpp` — Unit tests & headless snapshot tests.

## Architecture & Toolkit Invariants

- **Use `logical-toolkit` v3.0.0 APIs only:** Include `<logical-toolkit/Toolkit.hpp>`, `<logical-toolkit/SurfaceHost.hpp>`, `<logical-toolkit/Ui.hpp>`, `<logical-core/...>`.
- **No legacy UI layer:** Never introduce `lui::` or include `<logical-ui/...>` or `CairoInterop.hpp`.
- **Single cursor owner:** Do not call `wl_.setCursor(...)` from inside `onPaint` / `renderToBuffer`. Keep cursor updates tied to pointer state.
- **Detached process spawning:** Always use `lcore::ProcessRunner::spawnDetached(...)` / `spawnShellDetached(...)` (never raw single `fork()`/`system()`/`popen()` that leaves children attached to `logical-dock`).
- **VSync & 0% CPU idle:** Never add busy-wait timers. `nextWakeupMs()` must return `UINT64_MAX` when idle (or `surface.isFramePending()`).
- **Animations:** Never leave `ui.animateFrom(...)` active unconditionally on every frame for resting widgets — use `ui.animate(...)` / `ui.spring(...)` with stable IDs. Respect `ltk::snapAnimations()`.
- **Popups & menus:** `SurfaceHost::openFromPivot()` / `closeToPivot()` animate `popupScale_` (`0 → 1`). For non-scaling overflow/clip reveals, use `BoxStyle::heightReveal` / `Transform2D::clipReveal` with `clip = true` and `scaleX = scaleY = 1.0`.

## Build & Verify

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

## Git Workflow (Required)

Commit every change as soon as it is complete and verified (do not batch unrelated edits together).
Write a clear, concise commit message describing what changed.
Always append the following trailer at the end of every commit message (replace the model/agent name as appropriate):
Co-Authored-by: Antigravity (Model Name, e.g. Gemini Neon) <antigravity@localhost>

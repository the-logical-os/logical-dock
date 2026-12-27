# logical-dock (Pure C++20 + Cairo + Wayland)

Standalone C++20 port of the Quickshell `logical-dock` module (`~/.config/quickshell/logical-dock`), without Qt.

## Features

- **Wayland Layer-Shell + Hyprland**:
  - Multi-monitor support (`wl_output` / `xdg-output`), `zwlr_layer_shell_v1` overlay surface with dynamic `wl_surface_set_input_region` and `exclusive_zone` when pinned.
  - Auto-hide / hover-to-reveal / hide-when-fullscreen (`Hyprland` socket2 + `j/clients` + `j/monitors`).
- **Cairo + PangoCairo UI**:
  - Material You 3 theming synced from `~/.local/state/quickshell/user/generated/colors.json` and `~/.config/illogical-impulse/config.json`.
  - Normal (Windows 11 dashes + ripple) and Squircle (blurred icon ambient backdrop + macOS dot + clipped squircle ripple) icon modes, plus monochrome icon tinting.
  - Startup staircase entrance animation, press/pop/jelly animations, unlaunched hover tooltips.
  - Vertical dock height resize by dragging the separator (`42..96` px).
- **Search Widget**:
  - `off`, `icon`, `pill`, and `input` modes calling `qs -c ii ipc call search toggle` / `appsToggle`.
- **2D Drag & Drop**:
  - In-dock icon reordering with hysteresis deadband, smooth neighbor shift, and unclipped floating overlay icon.
  - Dragging a pinned icon outside the dock removes it with a poof animation.
  - External Wayland DnD (`wl_data_device`): drag folders onto the dock to pin them at the exact insertion slot (icons spread apart dynamically); drag files onto a pinned folder to copy (`gio copy`) or onto an app to raise its window.
- **Live Window Previews**:
  - Real-time `hyprland_toplevel_export_manager_v1` SHM window captures on hover/multi-window click, with title, close button, click-to-activate/minimize, and middle-click-to-close.
- **Context Menu & Folder Popup**:
  - Right-click menus for Apps, Search, Folders, and Applications (`.desktop` actions, New window, Close/Close all, Force kill, Pin/Unpin, Squircle toggle, Search widget mode switcher) with `hyprland_focus_grab_v1`.
  - Interactive Folder Stack popup with Grid/List view, name/date sorting, hidden files toggle, navigation stack, image thumbnails (`stb_image`), inline right-click file actions, incoming file drop, and outgoing Wayland DnD.
- **Progress Indicators**:
  - Window-title progress parsing + `scripts/dock-progress-service.py` (D-Bus Unity LauncherEntry, KDE JobViewServer, GTK Busy, browser downloads, busy terminals).

## Dependencies (Fedora)

```bash
sudo dnf install cairo-devel pango-devel wayland-devel wayland-protocols-devel libxkbcommon-devel librsvg2-devel glib2-devel cmake ninja-build gcc-c++
```

## Build & Run

```bash
cmake -B build -G Ninja
cmake --build build
./build/logical-dock
```

# `logical-toolkit` v3.0.0 — API Reference & Architecture Guide

Unified C++20 core, Wayland, package management, and declarative Material 3 Expressive UI toolkit for The Logical Desktop.

---

## 1. Overview & Build Integration

### Architecture Layers & Namespaces

| Layer | CMake Target | Umbrella Header | Namespace(s) | Purpose |
|---|---|---|---|---|
| **Core** | `logical-toolkit::core` | `<logical-toolkit/Core.hpp>` / `<logical-core/LogicalCore.hpp>` | `lcore::` (`ltk::core::` alias) | IPC, inotify watcher, async process runner, clipboard, paths, strings, steady clock |
| **Pkg** (optional) | `logical-toolkit::pkg` | `<logical-pkg/LogicalPkg.hpp>` | `lpkg::` | Async DNF package manager & output parser (`STATIC`, controlled by `LOGICAL_TOOLKIT_BUILD_PKG=ON`) |
| **Wayland** | `logical-toolkit::wayland` | `<logical-toolkit/wayland/Wayland.hpp>` | `ltk::wayland::` | `AppLoop`, XDG/layer-shell/popup surfaces, SHM triple-buffering, DnD, foreign toplevels |
| **UI** | `logical-toolkit::ui` | `<logical-toolkit/Ui.hpp>` | `ltk::` (+ opt-in `ltk::interop::`) | Declarative 2-pass layout, M3 Expressive theme, springs, `Painter`, widgets, `TextFieldState`, `Image` |
| **Toolkit** | `logical-toolkit::toolkit` | `<logical-toolkit/Toolkit.hpp>` | `ltk::` | Umbrella library adding `SurfaceHost` (links `core` + `wayland` + `ui`) |

> **Deprecated legacy layer:** Headers under `ui/include/logical-ui/` (`lui::`, `Draw.hpp`, `Components.hpp`, `Widgets.hpp`, `LatexMath.hpp`, `Markdown.hpp`, `TextFieldController.hpp`, `TextLayout.hpp`, `Types.hpp`) are kept only for legacy compatibility. All new and ported modules must use `ltk::` / `ltk::wayland::`.

### CMake Usage

```cmake
find_package(logical-toolkit 3 CONFIG REQUIRED)

add_executable(my-app src/main.cpp)
target_link_libraries(my-app PRIVATE logical-toolkit::toolkit)
# Or link individual layers:
#   logical-toolkit::core
#   logical-toolkit::pkg      # if LOGICAL_TOOLKIT_BUILD_PKG was ON
#   logical-toolkit::wayland
#   logical-toolkit::ui
```

All targets require C++20 (`cxx_std_20`). Config package exposes:
- `LOGICAL_TOOLKIT_PROTOCOLS_DIR` (also aliased as `LOGICAL_CORE_PROTOCOLS_DIR`)
- `LOGICAL_TOOLKIT_CMAKE_DIR`

### pkg-config

`logical-toolkit.pc`:
- `Requires: cairo pangocairo wayland-client xkbcommon`
- `Libs: -L${libdir} -llogical-toolkit -llogical-toolkit-ui -llogical-toolkit-wayland -llogical-toolkit-core -pthread`

### Wayland Protocol Helpers (`cmake/LogicalWayland.cmake`)

- `add_wayland_protocol(XML_NAME)` — runs `wayland-scanner` (`client-header` + `private-code`) into `${GEN_DIR}` (defaults to `${CMAKE_CURRENT_BINARY_DIR}/generated`) and appends to `PROTO_SRCS` / `PROTO_HDRS`.
- `logical_wayland_protocols(TARGET_NAME xml1 xml2 ...)` — generates protocol sources into `${CMAKE_CURRENT_BINARY_DIR}/generated_${TARGET_NAME}`, attaches them via `target_sources(... PRIVATE ...)`, and adds the private include dir.

Resolution order: `${PROTO_DIR}`, `${LOGICAL_TOOLKIT_PROTOCOLS_DIR}`, `${LOGICAL_CORE_PROTOCOLS_DIR}`, then system `wayland-protocols` (`pkgdatadir`).

---

## 2. Wayland Layer (`ltk::wayland`)

### `AppLoop` (`Wayland.hpp` / `AppLoop.hpp`)

`using WaylandApp = AppLoop;`

| Category | Signatures |
|---|---|
| **Lifecycle** | `bool init(bool requireLayerShell = false)` / `void shutdown()` / `bool isInitialized() const` |
| **Event loop** | `bool enableSignalShutdown()` / `int run()` / `void quit(int exitCode = 0)` / `bool running() const` |
| **FD watches** | `int watchFd(int fd, short events, FdCallback cb)` / `void unwatchFd(int handle)` |
| **Poll providers** | `int addPollProvider(PollAppendFn appendFn, PollReadyFn readyFn)` / `void removePollProvider(int handle)` |
| **Timers** | `uint64_t addTimer(uint64_t delayMs, bool repeating, TimerCallback cb)` / `void cancelTimer(uint64_t timerId)` |
| **Tick hooks** | `int addTickHook(TickFn onTick, NextWakeupFn nextWakeup = nullptr)` / `void removeTickHook(int handle)` |
| **Manual poll** | `int displayFd() const` / `prepareDispatch()` / `cancelRead()` / `dispatchEvents()` / `flush()` / `roundtrip()` |
| **Frame pacing** | `void tick(uint64_t nowMs)` / `uint64_t nextWakeupMs(uint64_t nowMs) const` / `void flushDirtySurfaces()` / `bool hasReadyDirtySurface() const` |
| **Cursor & DnD** | `void setCursor(CursorKind kind)` / `bool startOutgoingDrag(wl_surface *originSurface, const std::vector<std::pair<std::string, std::string>> &mimePayloads, const uint8_t *iconArgb32 = nullptr, int iconW = 0, int iconH = 0, int iconStride = 0)` |
| **Focus grab** | `addPersistentSurface(wl_surface *)` / `removePersistentSurface(wl_surface *)` / `addDismissableSurface(wl_surface *, std::function<void()> onDismiss)` / `removeDismissableSurface(wl_surface *)` / `bool hasActiveFocusGrab() const` |
| **Clipboard (static)** | `static void setClipboardText(const std::string &text)` / `static std::string getClipboardText()` |
| **SHM (static)** | `static bool allocateShmSlot(wl_shm *shm, ShmSlot &slot, int w, int h)` / `static void destroyShmSlot(ShmSlot &slot)` |
| **Outputs** | `const std::vector<std::unique_ptr<OutputInfo>> &outputs() const` / `findOutputByWl(wl_output *)` / `findOutputByName(const std::string &)` / `primaryOutput()` |
| **Input state** | `uint32_t currentMods() const` / `uint32_t lastPointerSerial() const` / `uint32_t pointerEnterSerial() const` |
| **Escape hatches** | `display()`, `registry()`, `compositor()`, `shm()`, `seat()`, `layerShell()`, `xdgWmBase()`, `viewporter()`, `fractionalScaleMgr()`, `decorationMgr()`, `dialogMgr()`, `xdgImporter()` |

Callback typedefs:
- `FdCallback = std::function<void(int fd, short revents)>`
- `PollAppendFn = std::function<void(std::vector<pollfd> &fds)>`
- `PollReadyFn = std::function<void(const std::vector<pollfd> &fds, size_t startIdx, size_t endIdx)>`
- `TimerCallback = std::function<void()>`
- `TickFn = std::function<void(uint64_t nowMs)>`
- `NextWakeupFn = std::function<uint64_t(uint64_t nowMs)>`

Global hooks: `onOutputAdded`, `onOutputRemoved`, `onModifiersChanged`, `onRegistryGlobal`, `onRegistryRemove`.

`CursorKind` enum: `Default`, `Pointer`, `Text`, `Grab`, `Grabbing`, `Move`, `ResizeEW`, `ResizeNS`, `ResizeNWSE`, `ResizeNESW`, `Crosshair`, `NotAllowed`.

### Surfaces & Buffers (`Surface.hpp`, `Types.hpp`)

- **`ShmSlot`**: `wl_buffer *buffer`, `void *data`, `size_t size`, `int width`, `int height`, `int stride`, `bool busy`. Triple-buffered inside `SurfaceBase` (`ShmSlot slots_[3]`).
- **`PixelBufferView`**: `uint8_t *data`, `int bufW`, `int bufH`, `int stride`, `int logicalW`, `int logicalH`, `double scale`, `bool hasClip`, `IntRect clip`.
- **`SurfaceCallbacks`** (inherited by `SurfaceBase`):
  - `onPaint(const PixelBufferView &)`
  - `onConfigured(int width, int height)`
  - `onClosed()`
  - `onPointerEnter(double x, double y)` / `onPointerLeave()` / `onPointerMotion(double x, double y)`
  - `onPointerButton(const PointerButtonEvent &)` / `onPointerScroll(const PointerScrollEvent &)`
  - `onKeyboardFocus(bool focused)` / `onKey(const KeyEvent &)`
  - `DragDropCallbacks dnd` (`onEnter`, `onEnterData`, `onMotion`, `onLeave`, `onDrop`)

**`SurfaceBase`** key methods:
`wlSurface()`, `width()`, `height()`, `isConfigured()`, `isFramePending()`, `isDirty()`, `scaleFactor()`, `requestFrame()`, `setPaintBounds(x, y, w, h)`, `clearPaintBounds()`, `setInputRect(x, y, w, h)`, `setInputRects(rects)`, `clearInputRegion()`, `setOpaque(bool)`, `detachBuffer()`, `commit()`, `setExternalRenderer(bool)`, `externalRenderer()`.

| Surface Class | Config Struct | Notable Methods |
|---|---|---|
| `LayerSurface` | `LayerSurfaceConfig { output, layer, anchor, width, height, ns, keyboard, exclusiveZone, marginTop/Right/Bottom/Left, externalRenderer }` | `create()`, `destroy()`, `setSize()`, `setAnchor()`, `setLayer()`, `setMargins()`, `setExclusiveZone()`, `setKeyboardInteractivity()`, `zwlrLayerSurface()` |
| `ToplevelSurface` | `ToplevelConfig { width, height, title, appId, minWidth, minHeight, maxWidth, maxHeight, serverSideDecorations, modal, parentForeignHandle, externalRenderer }` | `create()`, `destroy()`, `setTitle()`, `setAppId()`, `setMinSize()`, `setMaxSize()`, `startMove(serial)`, `startResize(serial, edges)`, `setMinimized()`, `toggleMaximized()`, `isMaximized()`, `isActivated()`, `xdgSurface()`, `xdgToplevel()` |
| `PopupSurface` | `PopupConfig { parentLayer, parentXdg, width, height, anchorRect, placement, offsetX, offsetY, grab, grabSerial, interactive, inputRect, hasCustomInputRect }` | `create()`, `reposition()`, `destroy()`, `parentLayer()`, `parentXdg()` |

Helpers in `Types.hpp`:
- `Layer`: `Background`, `Bottom`, `Top`, `Overlay`
- `Anchor`: `None`, `Top`, `Bottom`, `Left`, `Right`, `All` (with `|`, `&`, `hasAnchor()`)
- `KeyboardInteractivity`: `None`, `Exclusive`, `OnDemand`
- `PopupPlacement`: `Below`, `Above`, `Left`, `Right`
- Modifiers: `kModShift`, `kModCtrl`, `kModAlt`, `kModSuper`; buttons: `kButtonLeft` (`0x110`), `kButtonRight` (`0x111`), `kButtonMiddle` (`0x112`)
- `computeShmBufferLayout(w, h, outStride, outSize)`
- `computeResizeEdges(x, y, w, h, border = 6.0)` / `cursorForResizeEdges(edges)`

### `ForeignToplevelManager` (`ForeignToplevel.hpp`)

- `ForeignToplevelInfo`: `id`, `appId`, `title`, `activated`, `minimized`, `maximized`, `fullscreen`, `outputs`.
- `CapturedWindowFrame`: `width`, `height`, `generation`, `std::vector<uint32_t> argb32Premul`.
- Methods: `init()`, `shutdown()`, `isInitialized()`, `toplevels()`, `findById(id)`, `activate(id)`, `setMinimized(id, minimized)`, `close(id)`, `canCapture()`, `requestCapture(id, nowMs, maxW = 300, maxH = 200, minIntervalMs = 125)`, `getCapture(id)`, `releaseCapture(id)`, `pruneCaptures(keepIds)`, `releaseAllCaptures()`.
- Callbacks: `onToplevelsChanged`, `onTitleChanged`, `onCaptureReady`.

### Bundled Wayland / Hyprland Protocols (`CMakeLists.txt`)

`xdg-shell`, `wlr-layer-shell-unstable-v1`, `wlr-foreign-toplevel-management-unstable-v1`, `hyprland-toplevel-export-v1`, `hyprland-focus-grab-v1`, `cursor-shape-v1`, `tablet-unstable-v2`, `xdg-output-unstable-v1`, `viewporter`, `fractional-scale-v1`, `xdg-decoration-unstable-v1`, `xdg-dialog-v1`, `xdg-foreign-unstable-v2`.

---

## 3. Toolkit Host (`ltk::SurfaceHost`)

Header: `<logical-toolkit/SurfaceHost.hpp>`

Bridges `wayland::AppLoop` + `wayland::SurfaceBase` + `UiContext`. Registers a tick hook on `loop` and binds all surface paint/input callbacks.

```cpp
SurfaceHost(wayland::AppLoop &loop, wayland::SurfaceBase &surface,
            const Theme &theme = Theme::dark());
void setTheme(const Theme &theme);
void setBuild(BuildFn fn); // BuildFn = std::function<void(UiContext &ui)>
void setAutoInputRegion(bool enabled);
void requestRedraw();
void renderOffscreen(Painter &painter, int logicalW, int logicalH, double nowMs);
```

**Pre-dispatch hooks** (return `true` to consume before `UiContext` sees the event):
`onBeforePointerMotion(x, y)`, `onBeforePointerLeave()`, `onBeforePointerButton(ev)`, `onBeforePointerScroll(ev)`, `onBeforeKey(ev)`.

### VSync Frame Pacing & 0% CPU Idle Contract

- Every input event calls `requestRedraw()` (`surface_.requestFrame()`), which coalesces renders to compositor `wl_surface::frame` callbacks.
- After `endFrame(painter)`, `SurfaceHost` sets `animating_ = ui_.needsRedraw() || (popupAnimActive_ && popupRunning)`.
- Only when `animating_` is `true` does it request another frame.
- `nextWakeupMs(nowMs)`:
  - Returns `0` if `popupCloseCallbackPending_`.
  - Returns `UINT64_MAX` when `!animating_`, `surface_.isFramePending()`, or `!surface_.isConfigured()` — allowing `poll()` to block indefinitely at **0% CPU** when idle.
  - Returns `16` ms only when animating and no frame callback is pending.

### Popup Pivot Animation API

```cpp
void openFromPivot(Vec2 pivotLocal);
void closeToPivot(std::function<void()> onSettled = {});
bool isPopupClosing() const;
void resetPopupAnimation();
```

- `openFromPivot` animates `popupScale_` (`0 -> 1`, `SpringSpec::fastSpatial()`) and `popupAlpha_` (`0 -> 1`, `SpringSpec::fastEffects()`) with a rounded clip reveal around `pivotLocal`.
- `closeToPivot` animates back to `0`; once settled (or immediately if `snapAnimations()` is true), `popupCloseCallbackPending_` fires `onSettled` safely from `onTick()` outside the paint call stack.

---

## 4. UI Engine (`ltk` — Layout, Styling, Painting, Input)

### `UiContext` (`ui/Context.hpp`)

- **Frame lifecycle:** `beginFrame(viewportW, viewportH, nowMs, theme)` -> build tree -> `endFrame(painter)` (2-pass measure -> arrange -> hit-test/draw).
- **Input:** `pointerEnter(x, y)`, `pointerLeave()`, `pointerMove(x, y)`, `pointerButton(button, pressed, x, y, mods, nowMs)`, `pointerScroll(dx, dy, x, y)`, `keyboardFocus(focused)`, `keyEvent(const KeyInput &ev, double nowMs)`.
- **Queries:** `viewportWidth()`, `viewportHeight()`, `nowMs()`, `theme()`, `desiredCursor()`, `needsAnimation()`, `needsRedraw()`, `nextWakeupMs(uint64_t)`, `isEnabled()`, `currentOpacity()`, `focusedId()`, `setFocus(id)`, `clearFocus()`, `hoveredId()`, `pressedId()`, `findNodeRect(id, outRect)`, `hasOpenOverlay()`, `setTooltipDelayMs(ms)`.
- **Scroll:** `setScrollOffset(key, x, y, animate = false)`, `scrollOffset(key)`, `setScrollOffsetByWidgetId(id, x, y, animate = false)`, `scrollOffsetByWidgetId(id)`.
- **ID scoping:** `pushId(IdKey)`, `popId()`, `makeId(IdKey)`, RAII `idScope(IdKey)`.
- **State store:** `template <typename T> T &state(IdKey key, T initial = T{})`, `setStateGcFrames(uint64_t frames)`.
- **Enabled scoping:** `pushEnabled(bool)`, `popEnabled()`, `enabled(bool, ChildFn)` (applies `0.45` opacity dimming + input gating).
- **Layout primitives:** `box`, `column`, `row`, `stack`, `wrap`, `grid`, `scrollArea`, `overlay` (alias `portal`), `spacer(weight)`, `fixedSpacer(w, h)`, `divider(DividerOpts)`, `aspectRatio(ratio, children, width, id)`, `clip(radii, children, id)`.
- **Custom drawing:** `canvas(width, height, CanvasFn, id, interact)`.

### `WidgetResponse` (`ui/Style.hpp`)

Fields: `id`, `rect`, `hovered`, `pressed`, `clicked`, `rightClicked`, `doubleClicked`, `dragging`, `dragDelta`, `scrolled`, `scrollDelta`, `focused`, `blurred`, `changed`, `submitted`, `clickPos`.

### `BoxStyle` & `Transform2D` (`ui/Style.hpp`)

- **`BoxStyle`**: `id`, `width` (`SizeSpec`), `height` (`SizeSpec`), `padding` (`Insets`), `margin` (`Insets`), `gap`, `align` (`Align`), `justify` (`Justify`), `radius` (`CornerRadii`), `bg` (`Color`), `linearGradient`, `radialGradient`, `border` (`BorderStyle`), `shadow` (`ShadowStyle`), `opacity`, `transform` (`Transform2D`), `clip`, `translucentHint`, `blurHint`, `bgImage`, `bgImageFit`, `offset` (`Vec2`), `interact` (`InteractOpts`), `heightReveal` (`double`, default `1.0`).
- **`Transform2D`**: `translate` (`Vec2`), `scaleX`, `scaleY`, `rotateRad`, `originX` (`0.5`), `originY` (`0.5`), `hasAbsolutePivot`, `pivot` (`Vec2`), `clipReveal` (`double`, default `1.0`).
- **`SizeSpec`**: `Auto()`, `Fill()`, `Fixed(px)`, `Weight(w)`, `MinMax(mn, mx)`, `Min(mn)`, `Max(mx)`.
- **`Align`**: `Start`, `Center`, `End`, `Stretch`.
- **`Justify`**: `Start`, `Center`, `End`, `SpaceBetween`, `SpaceAround`, `SpaceEvenly`.

### `Painter`, `CairoInterop`, `Image`, `TextFieldState`

- **`Painter` (`ui/Painter.hpp`)**:
  - Factories: `createOffscreen(logicalW, logicalH, scale = 1.0)`, `createForArgb32Buffer(data, bufW, bufH, stride, scale = 1.0)`.
  - State: `save()`, `restore()`, `translate()`, `scale()`, `rotate()`, `clipRect()`, `clipRoundedRect()`, `beginLayer()`, `endLayer(alpha)`, `setDestinationOut(bool)`, `clear()`.
  - Shapes: `fillRect`, `strokeRect`, `fillRoundedRect`, `strokeRoundedRect`, `fillLinearGradient`, `fillRadialGradient`, `drawShadow`, `fillCircle`, `strokeCircle`, `fillArc`, `strokeArc`, `drawLine`, `drawPolygon`, `drawScallopedCircle`, `drawMaterialShape`, `drawConcaveCorner`.
  - Paths: `beginPath`, `moveTo`, `lineTo`, `curveTo`, `quadTo`, `arc`, `closePath`, `fillPath`, `strokePath`, `clipPath`.
  - Text/icons/images/markdown: `measureText`, `drawText`, `drawIcon`, `drawImage`, `measureMarkdown`, `drawMarkdown`, `escapeMarkup`, `clearCaches`, `snapshotImage`, `savePng`, `samplePixel`.
- **`CairoInterop` (`ui/CairoInterop.hpp`)** — explicit opt-in only (never included by `Ui.hpp` or `Toolkit.hpp`):
  - `ltk::interop::wrapCairoContext(cairo_t *cr, double scale = 1.0)`
  - `ltk::interop::getCairoContext(const Painter &painter)`
- **`Image` (`ui/Image.hpp`)**: `fromFile`, `fromSvgData`, `fromRgba8`, `fromBgra8`, `fromArgb32Premul`, `decodeToArgb32` (thread-safe), `blurred(sigma)`, `monochromeTinted(primary, desaturate, tintWeight)`, `ambientBackdrop(tileSize, zoom, alphaScale)`, `copyArgb32Premul`, `dominantColor`.
- **`TextFieldState` (`ui/TextField.hpp`)**: `setDefaultClipboard`, `setClipboard`, `setText`, `text`, `clear`, `cursor`, `anchor`, `hasSelection`, `selStart`, `selEnd`, `selectedText`, `selectAll`, `selectStem`, `clearSelection`, `setSelection`, `setUndoEnabled`, `undo`, `redo`, `clearHistory`, `handleKey`, `handleClick`, `handleDrag`, `handlePointerUp`, `syncLayout`, `ensureCaretVisible`, `scrollX`/`scrollY`, `lastEditMs`.

---

## 5. M3 Expressive Theme & Spring Animations

### `Theme` (`ui/Theme.hpp`)

- Factories: `Theme::dark(opts)`, `Theme::light(opts)`, `Theme::loadFromColorsJson(path = "", opts = {})` (reads `~/.config/logical/colors.json` with quickshell fallback when `path` is empty).
- Mutators: `applyColorToken(key, colorOrHex)`, `recomputeDerived(opts)`, `stateLayer(base, onBase, hover, press)`.
- Core color roles: `background`/`onBackground`, `surface`, `surfaceDim`, `surfaceBright`, `surfaceContainerLowest`/`Low`/``/`High`/`Highest`, `onSurface`, `onSurfaceVariant`, `inverseSurface`, `inverseOnSurface`, `primary`/`onPrimary`/`primaryContainer`/`onPrimaryContainer`, `secondary*`, `tertiary*`, `error*`, `success*`, `outline`, `outlineVariant`, `shadow`, `scrim`.
- Derived layer tokens: `layer0`..`layer3` (with `Base`, `onLayer*`, `Hover`, `Active`, `layer0Border`), `primaryHover`, `primaryActive`, `subtext`, `tooltip`/`onTooltip`, `codeBg`, `shadowSoft`.
- Radii: `radiusUnsharpen` (`2`), `radiusXs` (`8`), `radiusSm` (`12`), `radiusMd` (`17`), `radiusLg` (`23`), `radiusXl` (`30`), `radiusFull` (`9999`).
- Typography presets: `displayLarge()`, `headlineSmall()`, `titleLarge()`, `titleMedium()`, `titleSmall()`, `bodyLarge()`, `bodyMedium()`, `bodySmall()`, `labelLarge()`, `labelMedium()`, `labelSmall()`.

### Global Animation Snap (Game Mode)

```cpp
void ltk::setSnapAnimations(bool snap);
bool ltk::snapAnimations();
```

### `SpringSpec` Presets (`ui/Types.hpp`)

| Preset | Alias | Stiffness | Damping Ratio | `posEps` | `velEps` |
|---|---|---|---|---|---|
| `SpatialFast()` | `fastSpatial()` | `800.0` | `0.60` | `0.001` | `0.005` |
| `SpatialDefault()` | `defaultSpatial()` | `380.0` | `0.80` | `0.001` | `0.005` |
| `SpatialSlow()` | `slowSpatial()` | `200.0` | `0.80` | `0.001` | `0.005` |
| `EffectsFast()` | `fastEffects()` | `3800.0` | `1.00` | `0.001` | `0.005` |
| `EffectsDefault()` | `defaultEffects()` | `1600.0` | `1.00` | `0.001` | `0.005` |
| `EffectsSlow()` | `slowEffects()` | `800.0` | `1.00` | `0.001` | `0.005` |
| `PixelFast()` | — | `520.0` | `0.84` | `0.15` | `1.5` |
| `PixelDefault()` | — | `380.0` | `0.84` | `0.15` | `1.5` |
| `PixelSmooth()` | — | `320.0` | `1.00` | `0.2` | `1.5` |

### `SpringValue` & Animation Pool API

- `SpringValue`: `setImmediate(v)`, `animateTo(target, spec, nowMs)`, `animateFromTo(from, to, spec, nowMs, initialVel = 0)`, `impulse(deltaVel, nowMs)`, `step(dtSec)`, `update(nowMs)`, `value()`, `target()`, `velocity()`, `running()`.
- `AnimValue`: `setImmediate(v)`, `animateTo(target, durationMs, easing, nowMs)`, `animateFromTo(from, to, durationMs, easing, nowMs, delayMs = 0)`, `update(nowMs)`, `value()`, `target()`, `running()`.
- `UiContext` pool:
  - `double animate(IdKey key, double target, SpringSpec spec = SpringSpec::defaultSpatial())`
  - `double animateFrom(IdKey key, double initial, double target, SpringSpec spec = SpringSpec::defaultSpatial())`
  - `double spring(IdKey key, double target, SpringSpec spec = SpringSpec::SpatialDefault())`
  - `double springFrom(IdKey key, double initial, double target, SpringSpec spec = SpringSpec::SpatialDefault())`
  - `Color animateColor(IdKey key, const Color &target, SpringSpec spec = SpringSpec::EffectsDefault())`
  - `bool isSpringRunning(IdKey key) const`
  - `double tween(IdKey key, double target, double durationMs, EasingType easing = EasingType::OutCubic)`

---

## 6. Built-in Widgets Reference (`ui/Widgets.hpp` & `ui/Context.hpp`)

| Method | Signature | Options Struct | Key Fields |
|---|---|---|---|
| `text` | `void text(value, style={}, width=Auto, id={})` | `TextStyle` | `sizePx`, `weight`, `widthAxis`, `lineHeight`, `family`, `color`, `align`, `wrap`, `ellipsize`, `elideMiddle`, `maxLines`, `selectable`, `markup` |
| `markdown` | `void markdown(md, fontSize=13.0, width=Fill, id={})` | — | Cached Pango/Markdown rendering |
| `icon` | `void icon(name, style={}, id={})` | `IconStyle` | `sizePx`, `color`, `fill` (0..1), `weight` (-1=auto), `rotationRad`, `family` |
| `image` | `void image(img, width, height, fit=Cover, radii=0, id={})` | — | `ImageFit`: `Contain`, `Cover`, `Fill`, `None` |
| `button` | `WidgetResponse button(opts)` | `ButtonOpts` | `id`, `label`, `icon`, `variant` (`Filled`/`Tonal`/`Outlined`/`Text`/`Danger`), `width`, `height`, `fontSize`, `iconSize`, `iconFilled`, `pill`, `fullWidth`, `padding`, `tooltip` |
| `iconButton` | `WidgetResponse iconButton(opts)` | `IconButtonOpts` | `id`, `icon`, `variant` (`Standard`/`Filled`/`Tonal`/`Outlined`), `size`, `iconSize`, `toggleable`, `selected`, `fill`, `iconColor`, `tooltip` |
| `toggleSwitch` | `WidgetResponse toggleSwitch(bool &value, opts={})` | `SwitchOpts` | `id`, `label`, `description` |
| `switchRow` | `WidgetResponse switchRow(bool &value, opts)` | `SwitchOpts` | `id`, `label`, `description` |
| `checkbox` | `WidgetResponse checkbox(bool &value, opts={})` | `CheckboxOpts` | `id`, `label`, `indeterminate`, `error` |
| `radio` | `WidgetResponse radio(bool selected, opts={})` | `RadioOpts` | `id`, `label` |
| `slider` | `WidgetResponse slider(double &value, opts={})` | `SliderOpts` | `id`, `min`, `max`, `steps`, `label`, `icon`, `showValueLabel`, `expressive`, `width`, `height` |
| `stepper` | `WidgetResponse stepper(double &value, opts)` | `StepperOpts` | `id`, `label`, `description`, `min`, `max`, `step`, `suffix`, `precision`, `controlWidth` |
| `segmented` | `WidgetResponse segmented(int &selectedIndex, opts)` | `SegmentedOpts` | `id`, `labels`, `icons`, `width`, `height` |
| `chip` | `WidgetResponse chip(opts, bool *outCloseClicked=nullptr)` | `ChipOpts` | `id`, `label`, `icon`, `kind` (`Assist`/`Filter`/`Input`/`Suggestion`), `selected`, `closable`, `elevated` |
| `dropdown` / `comboBox` | `WidgetResponse dropdown(int &selectedIndex, opts)` | `DropdownOpts` | `id`, `items`, `label`, `leadingIcon`, `width`, `height`, `maxMenuHeight` |
| `expandable` | `WidgetResponse expandable(bool &expanded, opts, children)` | `ExpandableOpts` | `id`, `title`, `subtitle`, `icon`, `showHeader`, `width`, `headerPadding`, `contentPadding`, `gap`, `radius`, `bg`, `border` |
| `animatedReveal` | `void animatedReveal(id, bool visible, children)` | — | Spring-animated height/opacity reveal |
| `textField` | `WidgetResponse textField(TextFieldState &state, opts={})` | `TextFieldOpts` | `id`, `label`, `placeholder`, `leadingIcon`, `trailingIcon`, `multiline`, `password`, `width`, `height`, `fontSize`, `roundedPill` |
| `colorSwatch` | `WidgetResponse colorSwatch(opts)` | `ColorSwatchOpts` | `id`, `color`, `size`, `selected`, `showBorder`, `tooltip` |
| `badge` | `void badge(opts={})` | `BadgeOpts` | `text` (empty -> 6px dot), `bg`, `fg` |
| `progressBar` | `void progressBar(opts)` | `ProgressOpts` | `id`, `value`, `indeterminate`, `wavy`, `height`, `width`, `color`, `trackColor` |
| `spinner` | `void spinner(opts={})` | `SpinnerOpts` | `id`, `size`, `thickness`, `expressive`, `color` |
| `toast` | `void toast(opts, onAction={})` | `ToastOpts` | `id`, `text`, `isError`, `actionLabel`, `show` |
| `contextMenu` | `int contextMenu(bool &open, opts)` | `ContextMenuOpts` | `id`, `anchorPos`, `width`, `items` (`MenuItemOpts { id, label, icon, shortcut, selected, danger, dividerAfter }`) |
| `modal` | `void modal(bool &open, opts, children)` | `OverlayOpts` | `id`, `zIndex`, `scrim`, `scrimColor`, `dismissOnScrimClick`, `dismissOnEscape`, `anchorPos`, `useAnchorPos`, `alignX`, `alignY`, `onDismiss` |
| `dialog` | `int dialog(bool &open, opts, body={})` | `DialogOpts` | `id`, `icon`, `headline`, `supportingText`, `width`, `buttons`, `dismissOnScrimClick`, `dismissOnEscape` |
| `card` | `WidgetResponse card(opts, children)` | `CardOpts` | `id`, `variant` (`Elevated`/`Filled`/`Outlined`), `width`, `height`, `padding`, `margin`, `gap`, `radius`, `align`, `justify`, `interact` |
| `navRail` | `WidgetResponse navRail(int &selectedIndex, opts)` | `NavRailOpts` | `id`, `items` (`NavRailEntry { icon, label, badge }`), `width` |
| `tabs` | `WidgetResponse tabs(int &selectedIndex, opts)` | `TabsOpts` | `id`, `labels`, `icons`, `secondary`, `height` |
| `scrollArea` | `WidgetResponse scrollArea(opts, children)` | `ScrollOpts` | `id`, `width`, `height`, `padding`, `margin`, `gap`, `vertical`, `horizontal`, `showScrollbar`, `scrollSpeed`, `bg`, `radius`, `border` |

---

## 7. Core & Package Utilities (`lcore` / `lpkg`)

| Class / Module | Header | Key API |
|---|---|---|
| `IpcServer` | `logical-core/IpcServer.hpp` | `IpcServer(serviceName, IpcServerOptions{singleInstance, sendReply, allowSubscribe})`, `start()`, `stop()`, `fd()`, `appendPollFds(fds)`, `processEvents()`, `broadcast(line)`, `onCommand`, `onRequest`, `onSubscribe`, static `socketPathFor`, `sendCommand`, `isDaemonRunning` |
| `ConfigWatcher` | `logical-core/ConfigWatcher.hpp` | `init()`, `close()`, `fd()`, `addDirectory(dirPath, mask)`, `removeWatch(wd)`, `processEvents(cb)`, `schedule(ch, nowMs, debounceMs=80)`, `scheduleUnchecked`, `suppress(ch, untilMs)`, `isSuppressed`, `takeIfReady`, `takeReady`, `nextWakeupMs`, `clearPending` |
| `ProcessRunner` | `logical-core/ProcessRunner.hpp` | `wakeupFd()`, `processCompleted()`, `runAsync`, `runAsyncWithStdin`, `runAsyncWithTimeout`, `runShellAsync`, `runJob`, `spawnDetachedAsync`, static `enrichedPathEnv`, `resolveExecutable`, `spawnDetached`, `spawnShellDetached`, `spawnDetachedWithStdin`, `runSync`, `runSyncWithStdin`, `runSyncWithTimeout` |
| `Clipboard` | `logical-core/Clipboard.hpp` | `setClipboardText`, `setClipboardMime`, `getClipboardText`, `listClipboardMimeTypes`, `getClipboardMimeToFile` |
| `Paths` | `logical-core/Paths.hpp` | `homeDir`, `configDir`, `stateDir`, `cacheDir`, `runtimeDir`, `expandTilde`, `detectColorsPath`, `userRuntimeSocketPath`, `atomicWriteFile` |
| `String` | `logical-core/String.hpp` | `trimCopy`, `toLowerCopy`, `shellQuote`, `shellSplitArgs` |
| `Time` | `logical-core/Time.hpp` | `steadyNowMs()`, `steadyNowMsF()` |
| `PackageManager` | `logical-pkg/PackageManager.hpp` | `wakeupFd()`, `processEvents()`, `checkInstalled`, `install`, `remove`, `startAction`, `clearFeedback`, `stateFor`, `hasActiveOperation`, `activePackage`, `setSnapshotState`, `setCommandHooks`, `onStateChanged`, `secureWipe(s)` |
| `DnfStage` / `DnfOutputParser` | `logical-pkg/DnfStage.hpp` | `enum class DnfStage` (`Idle`..`Cancelled`), `enum class PackageAction` (`None`, `Install`, `Remove`), `DnfProgress`, `DnfOutputParser` (`reset`, `feedChunk`, `finish`, `progress`), `stageLabel`, `stripAnsiSequences`, `isValidPackageName` |

---

## 8. Minimal Native App Example & Migration Cheat Sheet

### Minimal Native App Skeleton

```cpp
#include <logical-toolkit/Toolkit.hpp>

int main() {
  ltk::wayland::AppLoop loop;
  if (!loop.init(/*requireLayerShell=*/false))
    return 1;
  loop.enableSignalShutdown();

  ltk::wayland::ToplevelSurface win(loop);
  ltk::wayland::ToplevelConfig cfg;
  cfg.title = "Native LTK App";
  cfg.appId = "org.logical.example";
  cfg.width = 480;
  cfg.height = 320;
  if (!win.create(cfg))
    return 1;

  ltk::Theme theme = ltk::Theme::loadFromColorsJson();
  ltk::SurfaceHost host(loop, win, theme);

  bool enabled = true;
  host.setBuild([&](ltk::UiContext &ui) {
    ltk::BoxStyle root;
    root.width = ltk::SizeSpec::Fill();
    root.height = ltk::SizeSpec::Fill();
    root.padding = ltk::Insets::all(20.0);
    root.gap = 12.0;
    root.bg = ui.theme().surfaceContainer;
    ui.column(root, [&]() {
      ui.text("Hello, logical-toolkit v3", ui.theme().titleLarge());
      ui.toggleSwitch(enabled, {.label = "Feature toggle"});
      if (ui.button({.label = "Quit"}).clicked)
        loop.quit(0);
    });
  });

  return loop.run();
}
```

### Legacy -> Native Migration Table

| Legacy Pattern | Native `logical-toolkit` v3 Replacement |
|---|---|
| `lui::` headers (`<logical-ui/...>`) | `<logical-toolkit/Toolkit.hpp>` or `<logical-toolkit/Ui.hpp>` (`ltk::`) |
| Custom `WaylandApp` / manual `poll()` loop | `ltk::wayland::AppLoop` (`watchFd`, `addPollProvider`, `addTickHook`, `run()`) |
| Raw `cairo_t*` drawing in app code | `ltk::SurfaceHost` + `ltk::UiContext` (`ui.canvas()` / `ltk::Painter`) |
| Manual `wl_surface_frame` loops | `SurfaceHost` automatic VSync & 0% CPU idle via `nextWakeupMs()` |
| Legacy `TextFieldController` | `ltk::TextFieldState` + `ui.textField(state, opts)` |
| Hardcoded timer tweens | `ui.animate()` / `ui.animateColor()` / `ltk::SpringSpec` presets |
| Legacy popup show/hide | `SurfaceHost::openFromPivot()` / `closeToPivot()` |

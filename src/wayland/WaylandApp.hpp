#pragma once

#include "core/Types.hpp"
#include <cairo/cairo.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

struct zwlr_layer_shell_v1;
struct zwlr_layer_surface_v1;
struct zwlr_foreign_toplevel_manager_v1;
struct zwlr_foreign_toplevel_handle_v1;
struct hyprland_toplevel_export_manager_v1;
struct hyprland_toplevel_export_frame_v1;
struct hyprland_focus_grab_manager_v1;
struct hyprland_focus_grab_v1;
struct wp_cursor_shape_manager_v1;
struct wp_cursor_shape_device_v1;
struct zxdg_output_manager_v1;
struct zxdg_output_v1;

namespace ldock {

enum class CursorKind { Default, Pointer, IBeam, SizeVer, Grabbing };

struct OutputInfo {
  uint32_t globalName = 0;
  wl_output *output = nullptr;
  zxdg_output_v1 *xdgOutput = nullptr;
  std::string name;
  int32_t x = 0;
  int32_t y = 0;
  int32_t width = 1920;
  int32_t height = 1080;
  int32_t scale = 1;
  bool done = false;
};

struct ShmSlot {
  wl_buffer *buffer = nullptr;
  void *data = nullptr;
  size_t size = 0;
  int width = 0;
  int height = 0;
  int stride = 0;
  bool busy = false;
};

class WaylandApp;
struct WaylandTrampolines;
struct ToplevelCloseBridge;
struct CaptureBridge;

class LayerSurface {
public:
  LayerSurface(WaylandApp &app);
  ~LayerSurface();

  bool create(wl_output *output, uint32_t layer, uint32_t anchor, int32_t width,
              int32_t height, const std::string &ns,
              uint32_t keyboardInteractivity = 0);
  void destroy();
  bool isCreated() const { return layerSurface_ != nullptr; }
  bool isConfigured() const { return configured_; }
  bool isFramePending() const { return framePending_; }

  void setSize(int32_t width, int32_t height);
  void setAnchor(uint32_t anchor);
  void setMargins(int32_t top, int32_t right, int32_t bottom, int32_t left);
  void setExclusiveZone(int32_t zone);
  void setKeyboardInteractivity(uint32_t mode);
  bool setInputRect(int32_t x, int32_t y, int32_t w, int32_t h);
  bool setEmptyInputRegion();
  void commitState();

  void requestFrame();
  int width() const { return width_; }
  int height() const { return height_; }
  wl_surface *surface() const { return surface_; }
  wl_output *output() const { return output_; }

  // Input & lifecycle callbacks
  std::function<void(cairo_t *, int, int)> onRender;
  std::function<void(int, int)> onConfigured;
  std::function<void(double, double)> onPointerEnter;
  std::function<void()> onPointerLeave;
  std::function<void(double, double, uint32_t)> onPointerMotion;
  std::function<void(uint32_t, bool, double, double, uint32_t)>
      onPointerButton; // button, pressed, x, y, serial
  std::function<void(double, double)> onPointerAxis; // dx, dy
  std::function<void(bool)> onKeyboardFocus;
  std::function<void(uint32_t, uint32_t, const std::string &)>
      onKey; // keysym, mods, utf8

  // External DnD callbacks
  std::function<void(double, double, const std::vector<std::string> &)>
      onDndEnter;
  std::function<void(double, double)> onDndMotion;
  std::function<void()> onDndLeave;
  std::function<void(double, double, const std::vector<std::string> &)>
      onDndDrop;

private:
  friend class WaylandApp;
  friend struct WaylandTrampolines;
  void handleConfigure(uint32_t serial, uint32_t w, uint32_t h);
  void drawFrame();
  ShmSlot *acquireSlot(int w, int h);
  void destroySlots();

  WaylandApp &app_;
  wl_output *output_ = nullptr;
  wl_surface *surface_ = nullptr;
  zwlr_layer_surface_v1 *layerSurface_ = nullptr;
  wl_callback *frameCb_ = nullptr;

  int width_ = 0;
  int height_ = 0;
  int reqWidth_ = 0;
  int reqHeight_ = 0;
  bool configured_ = false;
  bool dirty_ = false;
  bool framePending_ = false;
  bool hasInputRect_ = false;
  int32_t lastInputX_ = 0;
  int32_t lastInputY_ = 0;
  int32_t lastInputW_ = 0;
  int32_t lastInputH_ = 0;
  ShmSlot slots_[2]{};
};

struct WindowCaptureHandle {
  uint64_t toplevelId = 0;
  hyprland_toplevel_export_frame_v1 *frame = nullptr;
  ShmSlot slot{};
  uint32_t format = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  bool yInvert = false;
  bool inFlight = false;
  bool bufferDone = false;
  cairo_surface_t *latestSurface = nullptr;
  uint64_t lastCaptureMs = 0;
  WaylandApp *app = nullptr;
};

class WaylandApp {
public:
  WaylandApp();
  ~WaylandApp();

  bool init();
  void shutdown();

  int displayFd() const;
  void prepareDispatch();
  void flush();
  void dispatchEvents();
  void roundtrip();

  // Protocol accessors
  wl_display *display() const { return display_; }
  wl_compositor *compositor() const { return compositor_; }
  wl_shm *shm() const { return shm_; }
  zwlr_layer_shell_v1 *layerShell() const { return layerShell_; }

  const std::vector<std::unique_ptr<OutputInfo>> &outputs() const {
    return outputs_;
  }
  OutputInfo *findOutputByWl(wl_output *out) const;
  OutputInfo *findOutputByName(const std::string &name) const;

  const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels() const {
    return toplevels_;
  }
  std::shared_ptr<ToplevelInfo> findToplevelById(uint64_t id) const;

  // Toplevel actions
  void activateToplevel(uint64_t id);
  void setToplevelMinimized(uint64_t id, bool minimized);
  void closeToplevel(uint64_t id);

  // Window capture for live previews
  void requestWindowCapture(uint64_t toplevelId, uint64_t nowMs);
  cairo_surface_t *getWindowCaptureSurface(uint64_t toplevelId) const;
  void releaseWindowCapture(uint64_t toplevelId);
  void pruneWindowCaptures(const std::vector<uint64_t> &keepIds);
  void releaseAllWindowCaptures();

  // Focus grab (for ContextMenu / FolderPopup)
  void startFocusGrab(const std::vector<wl_surface *> &surfaces,
                      std::function<void()> onCleared);
  void stopFocusGrab();

  // Cursor
  void setCursor(CursorKind kind);

  // Outgoing DnD (FolderPopup -> external app)
  void startOutgoingDrag(wl_surface *originSurface, const std::string &uriList,
                         const std::string &gnomeCopiedFiles,
                         cairo_surface_t *iconSurf);

  // Async DnD pipe polling
  int dndReadFd() const { return dndPipeFd_; }
  void processDndPipe();

  static uint64_t nowMs();

  // App callbacks
  std::function<void()> onToplevelsChanged;
  std::function<void(const std::shared_ptr<ToplevelInfo> &)>
      onToplevelTitleChanged;
  std::function<void()> onOutputsChanged;
  std::function<void(uint64_t)> onCaptureReady;

private:
  friend class LayerSurface;
  friend struct WaylandTrampolines;
  friend struct ToplevelCloseBridge;
  friend struct CaptureBridge;

  void registerSurface(LayerSurface *ls) { surfaces_.push_back(ls); }
  void unregisterSurface(LayerSurface *ls);
  LayerSurface *findSurface(wl_surface *surf) const;

  void handleToplevelRemoved(uint64_t id);
  void cleanupFocusGrab();
  void updateKeyModifiers(uint32_t modsDepressed, uint32_t modsLatched,
                          uint32_t modsLocked, uint32_t group);
  void finishDndRead();

  static bool createShmSlot(wl_shm *shm, ShmSlot &slot, int w, int h,
                            int stride, uint32_t wlFormat);
  static void destroyShmSlot(ShmSlot &slot);

  wl_display *display_ = nullptr;
  wl_registry *registry_ = nullptr;
  wl_compositor *compositor_ = nullptr;
  wl_shm *shm_ = nullptr;
  wl_seat *seat_ = nullptr;
  wl_pointer *pointer_ = nullptr;
  wl_keyboard *keyboard_ = nullptr;
  wl_data_device_manager *dataDeviceMgr_ = nullptr;
  wl_data_device *dataDevice_ = nullptr;
  zwlr_layer_shell_v1 *layerShell_ = nullptr;
  zwlr_foreign_toplevel_manager_v1 *toplevelMgr_ = nullptr;
  hyprland_toplevel_export_manager_v1 *exportMgr_ = nullptr;
  hyprland_focus_grab_manager_v1 *focusGrabMgr_ = nullptr;
  wp_cursor_shape_manager_v1 *cursorShapeMgr_ = nullptr;
  wp_cursor_shape_device_v1 *cursorShapeDev_ = nullptr;
  zxdg_output_manager_v1 *xdgOutputMgr_ = nullptr;

  xkb_context *xkbCtx_ = nullptr;
  xkb_keymap *xkbKeymap_ = nullptr;
  xkb_state *xkbState_ = nullptr;
  uint32_t currentMods_ = 0;

  std::vector<std::unique_ptr<OutputInfo>> outputs_;
  std::vector<LayerSurface *> surfaces_;
  std::vector<std::shared_ptr<ToplevelInfo>> toplevels_;
  uint64_t nextToplevelId_ = 1;

  // Input focus state
  LayerSurface *pointerFocus_ = nullptr;
  double pointerX_ = 0.0;
  double pointerY_ = 0.0;
  uint32_t lastPointerEnterSerial_ = 0;
  uint32_t lastPointerSerial_ = 0;
  uint32_t lastCursorShape_ = 0;
  LayerSurface *keyboardFocus_ = nullptr;

  // Focus grab
  hyprland_focus_grab_v1 *activeFocusGrab_ = nullptr;
  std::function<void()> onFocusGrabCleared_;

  // Window captures
  std::vector<std::unique_ptr<WindowCaptureHandle>> captures_;

  // Incoming DnD state
  wl_data_offer *currentOffer_ = nullptr;
  bool offerHasUriList_ = false;
  LayerSurface *dndSurface_ = nullptr;
  double dndX_ = 0.0;
  double dndY_ = 0.0;
  int dndPipeFd_ = -1;
  std::string dndPipeBuf_;
  std::vector<std::string> dndUris_;
  bool dndPendingDrop_ = false;
  bool dndEnteredSent_ = false;

  // Outgoing DnD state
  wl_data_source *outgoingSource_ = nullptr;
  wl_surface *outgoingIconSurf_ = nullptr;
  ShmSlot outgoingIconSlot_{};
  std::string outgoingUriList_;
  std::string outgoingGnomeFiles_;

public:
  // Wayland listener callbacks (public for static C struct dispatch)
  void onRegistryGlobal(uint32_t name, const char *iface, uint32_t version);
  void onRegistryRemove(uint32_t name);
  void onSeatCapabilities(uint32_t caps);
  void onPointerEnter(wl_surface *surf, double x, double y, uint32_t serial);
  void onPointerLeave(wl_surface *surf);
  void onPointerMotion(double x, double y);
  void onPointerButton(uint32_t serial, uint32_t button, uint32_t state);
  void onPointerAxis(uint32_t axis, double value);
  void onKeyboardKeymap(uint32_t format, int32_t fd, uint32_t size);
  void onKeyboardEnter(wl_surface *surf);
  void onKeyboardLeave(wl_surface *surf);
  void onKeyboardKey(uint32_t key, uint32_t state);
  void onKeyboardModifiers(uint32_t dep, uint32_t lat, uint32_t lock,
                           uint32_t grp);
  void onToplevelNew(zwlr_foreign_toplevel_handle_v1 *handle);
  void onDndOfferNew(wl_data_offer *offer);
  void onDndEnter(wl_surface *surf, double x, double y, wl_data_offer *offer,
                  uint32_t serial);
  void onDndLeave();
  void onDndMotion(double x, double y);
  void onDndDrop();
  void onOutgoingSourceSend(const char *mime, int32_t fd);
  void onOutgoingSourceEnd();
};

} // namespace ldock

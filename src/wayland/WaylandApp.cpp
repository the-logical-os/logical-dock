#include "wayland/WaylandApp.hpp"

#include "cursor-shape-v1-client-protocol.h"
#include "hyprland-focus-grab-v1-client-protocol.h"
#include "hyprland-toplevel-export-v1-client-protocol.h"
#include "wayland/WlrLayerShellProtocol.hpp"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <malloc.h>
#include <sstream>
#include <sys/mman.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace ldock {

namespace {

int createAnonFile(size_t size) {
  int fd = memfd_create("logical-dock-shm", MFD_CLOEXEC);
  if (fd < 0)
    return -1;
  if (ftruncate(fd, static_cast<off_t>(size)) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

std::vector<std::string> parseUriList(const std::string &raw) {
  std::vector<std::string> uris;
  std::istringstream ss(raw);
  std::string line;
  while (std::getline(ss, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.empty() || line[0] == '#')
      continue;
    uris.push_back(line);
  }
  return uris;
}

// =========================================================================
// Static Wayland listener structs
// =========================================================================

void handleBufferRelease(void *data, wl_buffer *) {
  auto *slot = static_cast<ShmSlot *>(data);
  slot->busy = false;
}

const wl_buffer_listener kBufferListener = {
    .release = handleBufferRelease,
};

} // namespace

struct WaylandTrampolines {
  static void layerConfigure(void *data, zwlr_layer_surface_v1 *ls,
                             uint32_t serial, uint32_t w, uint32_t h) {
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    static_cast<LayerSurface *>(data)->handleConfigure(serial, w, h);
  }
  static void layerClosed(void *data, zwlr_layer_surface_v1 *) {
    static_cast<LayerSurface *>(data)->destroy();
  }
  static void frameDone(void *data, wl_callback *cb, uint32_t) {
    wl_callback_destroy(cb);
    auto *self = static_cast<LayerSurface *>(data);
    self->frameCb_ = nullptr;
    self->framePending_ = false;
    if (self->dirty_) {
      self->drawFrame();
    }
  }

  static void registryGlobal(void *data, wl_registry *, uint32_t name,
                             const char *iface, uint32_t ver) {
    static_cast<WaylandApp *>(data)->onRegistryGlobal(name, iface, ver);
  }
  static void registryRemove(void *data, wl_registry *, uint32_t name) {
    static_cast<WaylandApp *>(data)->onRegistryRemove(name);
  }

  static void outputGeometry(void *data, wl_output *, int32_t x, int32_t y,
                             int32_t, int32_t, int32_t, const char *,
                             const char *, int32_t) {
    auto *o = static_cast<OutputInfo *>(data);
    o->x = x;
    o->y = y;
  }
  static void outputMode(void *data, wl_output *, uint32_t flags, int32_t w,
                         int32_t h, int32_t) {
    if (flags & WL_OUTPUT_MODE_CURRENT) {
      auto *o = static_cast<OutputInfo *>(data);
      o->width = w;
      o->height = h;
    }
  }
  static void outputDone(void *data, wl_output *) {
    auto *o = static_cast<OutputInfo *>(data);
    o->done = true;
  }
  static void outputScale(void *data, wl_output *, int32_t factor) {
    static_cast<OutputInfo *>(data)->scale = std::max(1, factor);
  }
  static void outputName(void *data, wl_output *, const char *name) {
    if (name)
      static_cast<OutputInfo *>(data)->name = name;
  }
  static void outputDescription(void *, wl_output *, const char *) {}

  static void xdgOutLogicalPos(void *data, zxdg_output_v1 *, int32_t x,
                               int32_t y) {
    auto *o = static_cast<OutputInfo *>(data);
    o->x = x;
    o->y = y;
  }
  static void xdgOutLogicalSize(void *data, zxdg_output_v1 *, int32_t w,
                                int32_t h) {
    auto *o = static_cast<OutputInfo *>(data);
    if (w > 0 && h > 0) {
      o->width = w;
      o->height = h;
    }
  }
  static void xdgOutDone(void *, zxdg_output_v1 *) {}
  static void xdgOutName(void *data, zxdg_output_v1 *, const char *name) {
    if (name)
      static_cast<OutputInfo *>(data)->name = name;
  }
  static void xdgOutDesc(void *, zxdg_output_v1 *, const char *) {}

  static void seatCaps(void *data, wl_seat *, uint32_t caps) {
    static_cast<WaylandApp *>(data)->onSeatCapabilities(caps);
  }
  static void seatName(void *, wl_seat *, const char *) {}

  static void ptrEnter(void *data, wl_pointer *, uint32_t serial,
                       wl_surface *surf, wl_fixed_t sx, wl_fixed_t sy) {
    static_cast<WaylandApp *>(data)->onPointerEnter(
        surf, wl_fixed_to_double(sx), wl_fixed_to_double(sy), serial);
  }
  static void ptrLeave(void *data, wl_pointer *, uint32_t, wl_surface *surf) {
    static_cast<WaylandApp *>(data)->onPointerLeave(surf);
  }
  static void ptrMotion(void *data, wl_pointer *, uint32_t, wl_fixed_t sx,
                        wl_fixed_t sy) {
    static_cast<WaylandApp *>(data)->onPointerMotion(wl_fixed_to_double(sx),
                                                     wl_fixed_to_double(sy));
  }
  static void ptrButton(void *data, wl_pointer *, uint32_t serial, uint32_t,
                        uint32_t button, uint32_t state) {
    static_cast<WaylandApp *>(data)->onPointerButton(serial, button, state);
  }
  static void ptrAxis(void *data, wl_pointer *, uint32_t, uint32_t axis,
                      wl_fixed_t value) {
    static_cast<WaylandApp *>(data)->onPointerAxis(axis,
                                                   wl_fixed_to_double(value));
  }
  static void ptrFrame(void *, wl_pointer *) {}
  static void ptrAxisSource(void *, wl_pointer *, uint32_t) {}
  static void ptrAxisStop(void *, wl_pointer *, uint32_t, uint32_t) {}
  static void ptrAxisDiscrete(void *, wl_pointer *, uint32_t, int32_t) {}
  static void ptrAxisValue120(void *, wl_pointer *, uint32_t, int32_t) {}
  static void ptrAxisRelativeDir(void *, wl_pointer *, uint32_t, uint32_t) {}
#ifdef WL_POINTER_WARP_SINCE_VERSION
  static void ptrWarp(void *, wl_pointer *, wl_fixed_t, wl_fixed_t) {}
#endif

  static void kbdKeymap(void *data, wl_keyboard *, uint32_t fmt, int32_t fd,
                        uint32_t size) {
    static_cast<WaylandApp *>(data)->onKeyboardKeymap(fmt, fd, size);
  }
  static void kbdEnter(void *data, wl_keyboard *, uint32_t, wl_surface *surf,
                       wl_array *) {
    static_cast<WaylandApp *>(data)->onKeyboardEnter(surf);
  }
  static void kbdLeave(void *data, wl_keyboard *, uint32_t, wl_surface *surf) {
    static_cast<WaylandApp *>(data)->onKeyboardLeave(surf);
  }
  static void kbdKey(void *data, wl_keyboard *, uint32_t, uint32_t,
                     uint32_t key, uint32_t state) {
    static_cast<WaylandApp *>(data)->onKeyboardKey(key, state);
  }
  static void kbdModifiers(void *data, wl_keyboard *, uint32_t, uint32_t dep,
                           uint32_t lat, uint32_t lock, uint32_t grp) {
    static_cast<WaylandApp *>(data)->onKeyboardModifiers(dep, lat, lock, grp);
  }
  static void kbdRepeatInfo(void *, wl_keyboard *, int32_t, int32_t) {}

  static void toplevelMgrToplevel(void *data,
                                  zwlr_foreign_toplevel_manager_v1 *,
                                  zwlr_foreign_toplevel_handle_v1 *h) {
    static_cast<WaylandApp *>(data)->onToplevelNew(h);
  }
  static void toplevelMgrFinished(void *, zwlr_foreign_toplevel_manager_v1 *) {}

  static void focusGrabCleared(void *data, hyprland_focus_grab_v1 *) {
    auto *app = static_cast<WaylandApp *>(data);
    auto cb = app->onFocusGrabCleared_;
    app->cleanupFocusGrab();
    if (cb)
      cb();
  }

  // Data offer / DnD
  static void offerOffer(void *data, wl_data_offer *, const char *mime) {
    auto *app = static_cast<WaylandApp *>(data);
    if (mime && std::strcmp(mime, "text/uri-list") == 0) {
      app->offerHasUriList_ = true;
    }
  }
  static void offerSourceActions(void *, wl_data_offer *, uint32_t) {}
  static void offerAction(void *, wl_data_offer *, uint32_t) {}

  static void dataDevOffer(void *data, wl_data_device *, wl_data_offer *id) {
    static_cast<WaylandApp *>(data)->onDndOfferNew(id);
  }
  static void dataDevEnter(void *data, wl_data_device *, uint32_t serial,
                           wl_surface *surf, wl_fixed_t x, wl_fixed_t y,
                           wl_data_offer *id) {
    static_cast<WaylandApp *>(data)->onDndEnter(
        surf, wl_fixed_to_double(x), wl_fixed_to_double(y), id, serial);
  }
  static void dataDevLeave(void *data, wl_data_device *) {
    static_cast<WaylandApp *>(data)->onDndLeave();
  }
  static void dataDevMotion(void *data, wl_data_device *, uint32_t,
                            wl_fixed_t x, wl_fixed_t y) {
    static_cast<WaylandApp *>(data)->onDndMotion(wl_fixed_to_double(x),
                                                 wl_fixed_to_double(y));
  }
  static void dataDevDrop(void *data, wl_data_device *) {
    static_cast<WaylandApp *>(data)->onDndDrop();
  }
  static void dataDevSelection(void *data, wl_data_device *,
                               wl_data_offer *id) {
    auto *app = static_cast<WaylandApp *>(data);
    if (id && id != app->currentOffer_)
      wl_data_offer_destroy(id);
  }

  static void dataSrcTarget(void *, wl_data_source *, const char *) {}
  static void dataSrcSend(void *data, wl_data_source *, const char *mime,
                          int32_t fd) {
    static_cast<WaylandApp *>(data)->onOutgoingSourceSend(mime, fd);
  }
  static void dataSrcCancelled(void *data, wl_data_source *) {
    static_cast<WaylandApp *>(data)->onOutgoingSourceEnd();
  }
  static void dataSrcDropPerformed(void *, wl_data_source *) {}
  static void dataSrcDragFinished(void *data, wl_data_source *) {
    static_cast<WaylandApp *>(data)->onOutgoingSourceEnd();
  }
  static void dataSrcAction(void *, wl_data_source *, uint32_t) {}
};

static const zwlr_layer_surface_v1_listener kLayerSurfaceListener = {
    .configure = WaylandTrampolines::layerConfigure,
    .closed = WaylandTrampolines::layerClosed,
};

static const wl_callback_listener kFrameListener = {
    .done = WaylandTrampolines::frameDone,
};

static const wl_registry_listener kRegistryListener = {
    .global = WaylandTrampolines::registryGlobal,
    .global_remove = WaylandTrampolines::registryRemove,
};

static const wl_output_listener kOutputListener = {
    .geometry = WaylandTrampolines::outputGeometry,
    .mode = WaylandTrampolines::outputMode,
    .done = WaylandTrampolines::outputDone,
    .scale = WaylandTrampolines::outputScale,
    .name = WaylandTrampolines::outputName,
    .description = WaylandTrampolines::outputDescription,
};

static const zxdg_output_v1_listener kXdgOutputListener = {
    .logical_position = WaylandTrampolines::xdgOutLogicalPos,
    .logical_size = WaylandTrampolines::xdgOutLogicalSize,
    .done = WaylandTrampolines::xdgOutDone,
    .name = WaylandTrampolines::xdgOutName,
    .description = WaylandTrampolines::xdgOutDesc,
};

static const wl_seat_listener kSeatListener = {
    .capabilities = WaylandTrampolines::seatCaps,
    .name = WaylandTrampolines::seatName,
};

static const wl_pointer_listener kPointerListener = {
    .enter = WaylandTrampolines::ptrEnter,
    .leave = WaylandTrampolines::ptrLeave,
    .motion = WaylandTrampolines::ptrMotion,
    .button = WaylandTrampolines::ptrButton,
    .axis = WaylandTrampolines::ptrAxis,
    .frame = WaylandTrampolines::ptrFrame,
    .axis_source = WaylandTrampolines::ptrAxisSource,
    .axis_stop = WaylandTrampolines::ptrAxisStop,
    .axis_discrete = WaylandTrampolines::ptrAxisDiscrete,
    .axis_value120 = WaylandTrampolines::ptrAxisValue120,
    .axis_relative_direction = WaylandTrampolines::ptrAxisRelativeDir,
#ifdef WL_POINTER_WARP_SINCE_VERSION
    .warp = WaylandTrampolines::ptrWarp,
#endif
};

static const wl_keyboard_listener kKeyboardListener = {
    .keymap = WaylandTrampolines::kbdKeymap,
    .enter = WaylandTrampolines::kbdEnter,
    .leave = WaylandTrampolines::kbdLeave,
    .key = WaylandTrampolines::kbdKey,
    .modifiers = WaylandTrampolines::kbdModifiers,
    .repeat_info = WaylandTrampolines::kbdRepeatInfo,
};

static const zwlr_foreign_toplevel_manager_v1_listener kToplevelMgrListener = {
    .toplevel = WaylandTrampolines::toplevelMgrToplevel,
    .finished = WaylandTrampolines::toplevelMgrFinished,
};

static const hyprland_focus_grab_v1_listener kFocusGrabListener = {
    .cleared = WaylandTrampolines::focusGrabCleared,
};

static const wl_data_offer_listener kDataOfferListener = {
    .offer = WaylandTrampolines::offerOffer,
    .source_actions = WaylandTrampolines::offerSourceActions,
    .action = WaylandTrampolines::offerAction,
};

static const wl_data_device_listener kDataDeviceListener = {
    .data_offer = WaylandTrampolines::dataDevOffer,
    .enter = WaylandTrampolines::dataDevEnter,
    .leave = WaylandTrampolines::dataDevLeave,
    .motion = WaylandTrampolines::dataDevMotion,
    .drop = WaylandTrampolines::dataDevDrop,
    .selection = WaylandTrampolines::dataDevSelection,
};

static const wl_data_source_listener kDataSourceListener = {
    .target = WaylandTrampolines::dataSrcTarget,
    .send = WaylandTrampolines::dataSrcSend,
    .cancelled = WaylandTrampolines::dataSrcCancelled,
    .dnd_drop_performed = WaylandTrampolines::dataSrcDropPerformed,
    .dnd_finished = WaylandTrampolines::dataSrcDragFinished,
    .action = WaylandTrampolines::dataSrcAction,
};

// =========================================================================
// ToplevelHandle context
// =========================================================================

struct ToplevelCtx {
  WaylandApp *app = nullptr;
  zwlr_foreign_toplevel_handle_v1 *handle = nullptr;
  std::shared_ptr<ToplevelInfo> info;
  std::string pendingAppId;
  std::string pendingTitle;
  bool pendingActivated = false;
  bool pendingMinimized = false;
  bool pendingMaximized = false;
  bool pendingFullscreen = false;
  bool initialDone = false;
  bool outputsChanged = false;
};

static void tlTitle(void *data, zwlr_foreign_toplevel_handle_v1 *,
                    const char *title) {
  static_cast<ToplevelCtx *>(data)->pendingTitle = title ? title : "";
}
static void tlAppId(void *data, zwlr_foreign_toplevel_handle_v1 *,
                    const char *appId) {
  static_cast<ToplevelCtx *>(data)->pendingAppId = appId ? appId : "";
}
static void tlOutputEnter(void *data, zwlr_foreign_toplevel_handle_v1 *,
                          wl_output *out) {
  auto *ctx = static_cast<ToplevelCtx *>(data);
  auto &outs = ctx->info->outputs;
  if (std::find(outs.begin(), outs.end(), out) == outs.end()) {
    outs.push_back(out);
    ctx->outputsChanged = true;
  }
}
static void tlOutputLeave(void *data, zwlr_foreign_toplevel_handle_v1 *,
                          wl_output *out) {
  auto *ctx = static_cast<ToplevelCtx *>(data);
  auto &outs = ctx->info->outputs;
  auto oldSize = outs.size();
  outs.erase(std::remove(outs.begin(), outs.end(), out), outs.end());
  if (outs.size() != oldSize)
    ctx->outputsChanged = true;
}
static void tlState(void *data, zwlr_foreign_toplevel_handle_v1 *,
                    wl_array *state) {
  auto *ctx = static_cast<ToplevelCtx *>(data);
  ctx->pendingActivated = false;
  ctx->pendingMinimized = false;
  ctx->pendingMaximized = false;
  ctx->pendingFullscreen = false;
  uint32_t *p = static_cast<uint32_t *>(state->data);
  size_t count = state->size / sizeof(uint32_t);
  for (size_t i = 0; i < count; ++i) {
    switch (p[i]) {
    case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED:
      ctx->pendingMaximized = true;
      break;
    case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED:
      ctx->pendingMinimized = true;
      break;
    case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED:
      ctx->pendingActivated = true;
      break;
    case ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN:
      ctx->pendingFullscreen = true;
      break;
    default:
      break;
    }
  }
}
static void tlDone(void *data, zwlr_foreign_toplevel_handle_v1 *) {
  auto *ctx = static_cast<ToplevelCtx *>(data);
  bool structuralChanged = !ctx->initialDone || ctx->outputsChanged ||
                           ctx->info->appId != ctx->pendingAppId ||
                           ctx->info->activated != ctx->pendingActivated ||
                           ctx->info->minimized != ctx->pendingMinimized ||
                           ctx->info->maximized != ctx->pendingMaximized ||
                           ctx->info->fullscreen != ctx->pendingFullscreen;
  bool titleChanged = (ctx->info->title != ctx->pendingTitle);

  ctx->info->appId = ctx->pendingAppId;
  if (titleChanged) {
    ctx->info->title = ctx->pendingTitle;
    ctx->info->hasCachedTitleProgress = false;
  }
  ctx->info->activated = ctx->pendingActivated;
  ctx->info->minimized = ctx->pendingMinimized;
  ctx->info->maximized = ctx->pendingMaximized;
  ctx->info->fullscreen = ctx->pendingFullscreen;
  ctx->initialDone = true;
  ctx->outputsChanged = false;

  if (structuralChanged) {
    if (ctx->app->onToplevelsChanged)
      ctx->app->onToplevelsChanged();
  } else if (titleChanged) {
    if (ctx->app->onToplevelTitleChanged)
      ctx->app->onToplevelTitleChanged(ctx->info);
  }
}
static void tlParent(void *, zwlr_foreign_toplevel_handle_v1 *,
                     zwlr_foreign_toplevel_handle_v1 *) {}

struct ToplevelCloseBridge {
  static void closed(void *data, zwlr_foreign_toplevel_handle_v1 *h);
};

static const zwlr_foreign_toplevel_handle_v1_listener kToplevelHandleListener =
    {
        .title = tlTitle,
        .app_id = tlAppId,
        .output_enter = tlOutputEnter,
        .output_leave = tlOutputLeave,
        .state = tlState,
        .done = tlDone,
        .closed = ToplevelCloseBridge::closed,
        .parent = tlParent,
};

// =========================================================================
// Hyprland Toplevel Export Frame Listener
// =========================================================================

struct CaptureBridge {
  static void onBuffer(void *data, hyprland_toplevel_export_frame_v1 *,
                       uint32_t fmt, uint32_t w, uint32_t h, uint32_t stride) {
    auto *cap = static_cast<WindowCaptureHandle *>(data);
    if (fmt == WL_SHM_FORMAT_ARGB8888 || fmt == WL_SHM_FORMAT_XRGB8888 ||
        fmt == WL_SHM_FORMAT_ABGR8888 || fmt == WL_SHM_FORMAT_XBGR8888) {
      cap->format = fmt;
      cap->width = w;
      cap->height = h;
      cap->stride = stride;
    }
  }
  static void onDamage(void *, hyprland_toplevel_export_frame_v1 *, uint32_t,
                       uint32_t, uint32_t, uint32_t) {}
  static void onFlags(void *data, hyprland_toplevel_export_frame_v1 *,
                      uint32_t flags) {
    auto *cap = static_cast<WindowCaptureHandle *>(data);
    cap->yInvert =
        (flags & HYPRLAND_TOPLEVEL_EXPORT_FRAME_V1_FLAGS_Y_INVERT) != 0;
  }
  static void onReady(void *data, hyprland_toplevel_export_frame_v1 *frame,
                      uint32_t, uint32_t, uint32_t);
  static void onFailed(void *data, hyprland_toplevel_export_frame_v1 *frame) {
    auto *cap = static_cast<WindowCaptureHandle *>(data);
    cap->inFlight = false;
    if (cap->frame == frame) {
      hyprland_toplevel_export_frame_v1_destroy(frame);
      cap->frame = nullptr;
    }
  }
  static void onLinuxDmabuf(void *, hyprland_toplevel_export_frame_v1 *,
                            uint32_t, uint32_t, uint32_t) {}
  static void onBufferDone(void *data,
                           hyprland_toplevel_export_frame_v1 *frame);
};

static const hyprland_toplevel_export_frame_v1_listener kExportFrameListener = {
    .buffer = CaptureBridge::onBuffer,
    .damage = CaptureBridge::onDamage,
    .flags = CaptureBridge::onFlags,
    .ready = CaptureBridge::onReady,
    .failed = CaptureBridge::onFailed,
    .linux_dmabuf = CaptureBridge::onLinuxDmabuf,
    .buffer_done = CaptureBridge::onBufferDone,
};

// =========================================================================
// LayerSurface Implementation
// =========================================================================

LayerSurface::LayerSurface(WaylandApp &app) : app_(app) {}

LayerSurface::~LayerSurface() { destroy(); }

bool LayerSurface::create(wl_output *output, uint32_t layer, uint32_t anchor,
                          int32_t width, int32_t height, const std::string &ns,
                          uint32_t keyboardInteractivity) {
  destroy();
  if (!app_.compositor() || !app_.layerShell())
    return false;

  output_ = output;
  reqWidth_ = width;
  reqHeight_ = height;

  surface_ = wl_compositor_create_surface(app_.compositor());
  if (!surface_)
    return false;

  layerSurface_ = zwlr_layer_shell_v1_get_layer_surface(
      app_.layerShell(), surface_, output, layer, ns.c_str());
  if (!layerSurface_) {
    wl_surface_destroy(surface_);
    surface_ = nullptr;
    return false;
  }

  zwlr_layer_surface_v1_add_listener(layerSurface_, &kLayerSurfaceListener,
                                     this);
  zwlr_layer_surface_v1_set_anchor(layerSurface_, anchor);
  zwlr_layer_surface_v1_set_size(layerSurface_, static_cast<uint32_t>(width),
                                 static_cast<uint32_t>(height));
  zwlr_layer_surface_v1_set_keyboard_interactivity(layerSurface_,
                                                   keyboardInteractivity);
  wl_surface_commit(surface_);

  app_.registerSurface(this);
  return true;
}

void LayerSurface::destroy() {
  app_.unregisterSurface(this);
  if (frameCb_) {
    wl_callback_destroy(frameCb_);
    frameCb_ = nullptr;
  }
  framePending_ = false;
  dirty_ = false;
  configured_ = false;
  hasInputRect_ = false;
  destroySlots();
  if (layerSurface_) {
    zwlr_layer_surface_v1_destroy(layerSurface_);
    layerSurface_ = nullptr;
  }
  if (surface_) {
    wl_surface_destroy(surface_);
    surface_ = nullptr;
  }
  width_ = 0;
  height_ = 0;
}

void LayerSurface::destroySlots() {
  for (auto &s : slots_) {
    WaylandApp::destroyShmSlot(s);
  }
}

void LayerSurface::setSize(int32_t width, int32_t height) {
  if (!layerSurface_)
    return;
  reqWidth_ = width;
  reqHeight_ = height;
  zwlr_layer_surface_v1_set_size(layerSurface_, static_cast<uint32_t>(width),
                                 static_cast<uint32_t>(height));
}

void LayerSurface::setAnchor(uint32_t anchor) {
  if (!layerSurface_)
    return;
  zwlr_layer_surface_v1_set_anchor(layerSurface_, anchor);
}

void LayerSurface::setMargins(int32_t top, int32_t right, int32_t bottom,
                              int32_t left) {
  if (!layerSurface_)
    return;
  zwlr_layer_surface_v1_set_margin(layerSurface_, top, right, bottom, left);
}

void LayerSurface::setExclusiveZone(int32_t zone) {
  if (!layerSurface_)
    return;
  zwlr_layer_surface_v1_set_exclusive_zone(layerSurface_, zone);
}

void LayerSurface::setKeyboardInteractivity(uint32_t mode) {
  if (!layerSurface_)
    return;
  zwlr_layer_surface_v1_set_keyboard_interactivity(layerSurface_, mode);
}

bool LayerSurface::setInputRect(int32_t x, int32_t y, int32_t w, int32_t h) {
  if (!surface_ || !app_.compositor())
    return false;
  if (w <= 0 || h <= 0) {
    x = y = w = h = 0;
  }
  if (hasInputRect_ && lastInputX_ == x && lastInputY_ == y &&
      lastInputW_ == w && lastInputH_ == h) {
    return false;
  }
  hasInputRect_ = true;
  lastInputX_ = x;
  lastInputY_ = y;
  lastInputW_ = w;
  lastInputH_ = h;

  wl_region *reg = wl_compositor_create_region(app_.compositor());
  if (w > 0 && h > 0) {
    wl_region_add(reg, x, y, w, h);
  }
  wl_surface_set_input_region(surface_, reg);
  wl_region_destroy(reg);
  return true;
}

bool LayerSurface::setEmptyInputRegion() { return setInputRect(0, 0, 0, 0); }

void LayerSurface::commitState() {
  if (surface_)
    wl_surface_commit(surface_);
}

void LayerSurface::handleConfigure(uint32_t /*serial*/, uint32_t w,
                                   uint32_t h) {
  width_ = static_cast<int>(w > 0 ? w : (reqWidth_ > 0 ? reqWidth_ : 1));
  height_ = static_cast<int>(h > 0 ? h : (reqHeight_ > 0 ? reqHeight_ : 1));
  configured_ = true;
  if (onConfigured)
    onConfigured(width_, height_);
  drawFrame();
}

void LayerSurface::requestFrame() {
  dirty_ = true;
  if (!configured_ || !surface_)
    return;
  if (!framePending_) {
    drawFrame();
  }
}

ShmSlot *LayerSurface::acquireSlot(int w, int h) {
  for (auto &s : slots_) {
    if (!s.busy) {
      if (s.width != w || s.height != h) {
        WaylandApp::destroyShmSlot(s);
        int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
        if (stride <= 0 ||
            !WaylandApp::createShmSlot(app_.shm(), s, w, h, stride,
                                       WL_SHM_FORMAT_ARGB8888)) {
          return nullptr;
        }
      }
      return &s;
    }
  }
  // If both are busy, overwrite slot 0 cleanly
  WaylandApp::destroyShmSlot(slots_[0]);
  int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
  if (stride <= 0 ||
      !WaylandApp::createShmSlot(app_.shm(), slots_[0], w, h, stride,
                                 WL_SHM_FORMAT_ARGB8888)) {
    return nullptr;
  }
  return &slots_[0];
}

void LayerSurface::drawFrame() {
  if (!configured_ || !surface_ || width_ <= 0 || height_ <= 0)
    return;
  dirty_ = false;

  ShmSlot *slot = acquireSlot(width_, height_);
  if (!slot || !slot->data || !slot->buffer)
    return;

  cairo_surface_t *csurf = cairo_image_surface_create_for_data(
      static_cast<unsigned char *>(slot->data), CAIRO_FORMAT_ARGB32, width_,
      height_, slot->stride);
  cairo_t *cr = cairo_create(csurf);

  cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
  cairo_paint(cr);
  cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

  if (onRender) {
    onRender(cr, width_, height_);
  }

  cairo_destroy(cr);
  cairo_surface_flush(csurf);
  cairo_surface_destroy(csurf);

  slot->busy = true;
  if (frameCb_) {
    wl_callback_destroy(frameCb_);
    frameCb_ = nullptr;
  }
  frameCb_ = wl_surface_frame(surface_);
  wl_callback_add_listener(frameCb_, &kFrameListener, this);
  framePending_ = true;

  wl_surface_attach(surface_, slot->buffer, 0, 0);
  wl_surface_damage_buffer(surface_, 0, 0, width_, height_);
  wl_surface_commit(surface_);
}

// =========================================================================
// WaylandApp Implementation
// =========================================================================

uint64_t WaylandApp::nowMs() {
  using namespace std::chrono;
  return static_cast<uint64_t>(
      duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
          .count());
}

WaylandApp::WaylandApp() = default;

WaylandApp::~WaylandApp() { shutdown(); }

bool WaylandApp::createShmSlot(wl_shm *shm, ShmSlot &slot, int w, int h,
                               int stride, uint32_t wlFormat) {
  if (!shm || w <= 0 || h <= 0 || stride <= 0)
    return false;
  int minStride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
  if (minStride <= 0 || stride < minStride)
    return false;
  size_t uStride = static_cast<size_t>(stride);
  size_t uH = static_cast<size_t>(h);
  if (uStride > static_cast<size_t>(std::numeric_limits<int32_t>::max()) / uH)
    return false;
  size_t sz = uStride * uH;
  int fd = createAnonFile(sz);
  if (fd < 0)
    return false;

  void *mem = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (mem == MAP_FAILED) {
    close(fd);
    return false;
  }

  wl_shm_pool *pool = wl_shm_create_pool(shm, fd, static_cast<int32_t>(sz));
  close(fd);
  if (!pool) {
    munmap(mem, sz);
    return false;
  }
  wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, wlFormat);
  wl_shm_pool_destroy(pool);

  if (!buf) {
    munmap(mem, sz);
    return false;
  }

  slot.buffer = buf;
  slot.data = mem;
  slot.size = sz;
  slot.width = w;
  slot.height = h;
  slot.stride = stride;
  slot.busy = false;
  wl_buffer_add_listener(buf, &kBufferListener, &slot);
  return true;
}

void WaylandApp::destroyShmSlot(ShmSlot &slot) {
  if (slot.buffer) {
    wl_buffer_destroy(slot.buffer);
    slot.buffer = nullptr;
  }
  if (slot.data) {
    munmap(slot.data, slot.size);
    slot.data = nullptr;
  }
  slot.size = 0;
  slot.width = 0;
  slot.height = 0;
  slot.stride = 0;
  slot.busy = false;
}

bool WaylandApp::init() {
  display_ = wl_display_connect(nullptr);
  if (!display_) {
    std::cerr << "[WaylandApp] Cannot connect to Wayland display\n";
    return false;
  }

  xkbCtx_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

  registry_ = wl_display_get_registry(display_);
  wl_registry_add_listener(registry_, &kRegistryListener, this);
  wl_display_roundtrip(display_);
  wl_display_roundtrip(display_);

  if (!compositor_ || !shm_ || !layerShell_) {
    std::cerr << "[WaylandApp] Missing required Wayland globals "
                 "(compositor/shm/wlr-layer-shell)\n";
    return false;
  }
  return true;
}

void WaylandApp::shutdown() {
  cleanupFocusGrab();
  if (dndPipeFd_ >= 0) {
    close(dndPipeFd_);
    dndPipeFd_ = -1;
  }
  if (currentOffer_) {
    wl_data_offer_destroy(currentOffer_);
    currentOffer_ = nullptr;
  }
  onOutgoingSourceEnd();

  for (auto &cap : captures_) {
    if (cap->frame)
      hyprland_toplevel_export_frame_v1_destroy(cap->frame);
    if (cap->latestSurface)
      cairo_surface_destroy(cap->latestSurface);
    destroyShmSlot(cap->slot);
  }
  captures_.clear();

  if (cursorShapeDev_) {
    wp_cursor_shape_device_v1_destroy(cursorShapeDev_);
    cursorShapeDev_ = nullptr;
  }
  if (cursorShapeMgr_) {
    wp_cursor_shape_manager_v1_destroy(cursorShapeMgr_);
    cursorShapeMgr_ = nullptr;
  }
  if (pointer_) {
    wl_pointer_destroy(pointer_);
    pointer_ = nullptr;
  }
  if (keyboard_) {
    wl_keyboard_destroy(keyboard_);
    keyboard_ = nullptr;
  }
  if (dataDevice_) {
    wl_data_device_destroy(dataDevice_);
    dataDevice_ = nullptr;
  }
  if (dataDeviceMgr_) {
    wl_data_device_manager_destroy(dataDeviceMgr_);
    dataDeviceMgr_ = nullptr;
  }
  if (seat_) {
    wl_seat_destroy(seat_);
    seat_ = nullptr;
  }
  if (focusGrabMgr_) {
    hyprland_focus_grab_manager_v1_destroy(focusGrabMgr_);
    focusGrabMgr_ = nullptr;
  }
  if (exportMgr_) {
    hyprland_toplevel_export_manager_v1_destroy(exportMgr_);
    exportMgr_ = nullptr;
  }
  if (toplevelMgr_) {
    zwlr_foreign_toplevel_manager_v1_destroy(toplevelMgr_);
    toplevelMgr_ = nullptr;
  }
  if (layerShell_) {
    zwlr_layer_shell_v1_destroy(layerShell_);
    layerShell_ = nullptr;
  }
  if (xdgOutputMgr_) {
    zxdg_output_manager_v1_destroy(xdgOutputMgr_);
    xdgOutputMgr_ = nullptr;
  }

  for (auto &o : outputs_) {
    if (o->xdgOutput)
      zxdg_output_v1_destroy(o->xdgOutput);
    if (o->output)
      wl_output_destroy(o->output);
  }
  outputs_.clear();

  if (xkbState_) {
    xkb_state_unref(xkbState_);
    xkbState_ = nullptr;
  }
  if (xkbKeymap_) {
    xkb_keymap_unref(xkbKeymap_);
    xkbKeymap_ = nullptr;
  }
  if (xkbCtx_) {
    xkb_context_unref(xkbCtx_);
    xkbCtx_ = nullptr;
  }

  if (shm_) {
    wl_shm_destroy(shm_);
    shm_ = nullptr;
  }
  if (compositor_) {
    wl_compositor_destroy(compositor_);
    compositor_ = nullptr;
  }
  if (registry_) {
    wl_registry_destroy(registry_);
    registry_ = nullptr;
  }
  if (display_) {
    wl_display_disconnect(display_);
    display_ = nullptr;
  }
}

int WaylandApp::displayFd() const {
  return display_ ? wl_display_get_fd(display_) : -1;
}

void WaylandApp::prepareDispatch() {
  if (!display_)
    return;
  while (wl_display_prepare_read(display_) != 0) {
    wl_display_dispatch_pending(display_);
  }
  wl_display_flush(display_);
}

void WaylandApp::flush() {
  if (display_)
    wl_display_flush(display_);
}

void WaylandApp::dispatchEvents() {
  if (!display_)
    return;
  wl_display_read_events(display_);
  wl_display_dispatch_pending(display_);
}

void WaylandApp::roundtrip() {
  if (display_)
    wl_display_roundtrip(display_);
}

void WaylandApp::unregisterSurface(LayerSurface *ls) {
  if (pointerFocus_ == ls)
    pointerFocus_ = nullptr;
  if (keyboardFocus_ == ls)
    keyboardFocus_ = nullptr;
  if (dndSurface_ == ls)
    dndSurface_ = nullptr;
  surfaces_.erase(std::remove(surfaces_.begin(), surfaces_.end(), ls),
                  surfaces_.end());
}

LayerSurface *WaylandApp::findSurface(wl_surface *surf) const {
  if (!surf)
    return nullptr;
  for (auto *ls : surfaces_) {
    if (ls->surface() == surf)
      return ls;
  }
  return nullptr;
}

OutputInfo *WaylandApp::findOutputByWl(wl_output *out) const {
  for (const auto &o : outputs_) {
    if (o->output == out)
      return o.get();
  }
  return nullptr;
}

OutputInfo *WaylandApp::findOutputByName(const std::string &name) const {
  for (const auto &o : outputs_) {
    if (o->name == name)
      return o.get();
  }
  return nullptr;
}

std::shared_ptr<ToplevelInfo> WaylandApp::findToplevelById(uint64_t id) const {
  for (const auto &tl : toplevels_) {
    if (tl->id == id)
      return tl;
  }
  return nullptr;
}

void WaylandApp::onRegistryGlobal(uint32_t name, const char *iface,
                                  uint32_t version) {
  std::string ifName(iface);
  if (ifName == wl_compositor_interface.name) {
    compositor_ = static_cast<wl_compositor *>(wl_registry_bind(
        registry_, name, &wl_compositor_interface, std::min(version, 6u)));
  } else if (ifName == wl_shm_interface.name) {
    shm_ = static_cast<wl_shm *>(
        wl_registry_bind(registry_, name, &wl_shm_interface, 1));
  } else if (ifName == wl_seat_interface.name) {
    seat_ = static_cast<wl_seat *>(wl_registry_bind(
        registry_, name, &wl_seat_interface, std::min(version, 8u)));
    wl_seat_add_listener(seat_, &kSeatListener, this);
    if (dataDeviceMgr_ && !dataDevice_) {
      dataDevice_ =
          wl_data_device_manager_get_data_device(dataDeviceMgr_, seat_);
      wl_data_device_add_listener(dataDevice_, &kDataDeviceListener, this);
    }
  } else if (ifName == wl_data_device_manager_interface.name) {
    dataDeviceMgr_ = static_cast<wl_data_device_manager *>(
        wl_registry_bind(registry_, name, &wl_data_device_manager_interface,
                         std::min(version, 3u)));
    if (seat_ && !dataDevice_) {
      dataDevice_ =
          wl_data_device_manager_get_data_device(dataDeviceMgr_, seat_);
      wl_data_device_add_listener(dataDevice_, &kDataDeviceListener, this);
    }
  } else if (ifName == zwlr_layer_shell_v1_interface.name) {
    layerShell_ = static_cast<zwlr_layer_shell_v1 *>(
        wl_registry_bind(registry_, name, &zwlr_layer_shell_v1_interface,
                         std::min(version, 4u)));
  } else if (ifName == zwlr_foreign_toplevel_manager_v1_interface.name) {
    toplevelMgr_ =
        static_cast<zwlr_foreign_toplevel_manager_v1 *>(wl_registry_bind(
            registry_, name, &zwlr_foreign_toplevel_manager_v1_interface,
            std::min(version, 3u)));
    zwlr_foreign_toplevel_manager_v1_add_listener(toplevelMgr_,
                                                  &kToplevelMgrListener, this);
  } else if (ifName == hyprland_toplevel_export_manager_v1_interface.name) {
    exportMgr_ =
        static_cast<hyprland_toplevel_export_manager_v1 *>(wl_registry_bind(
            registry_, name, &hyprland_toplevel_export_manager_v1_interface,
            std::min(version, 2u)));
  } else if (ifName == hyprland_focus_grab_manager_v1_interface.name) {
    focusGrabMgr_ =
        static_cast<hyprland_focus_grab_manager_v1 *>(wl_registry_bind(
            registry_, name, &hyprland_focus_grab_manager_v1_interface, 1));
  } else if (ifName == wp_cursor_shape_manager_v1_interface.name) {
    cursorShapeMgr_ =
        static_cast<wp_cursor_shape_manager_v1 *>(wl_registry_bind(
            registry_, name, &wp_cursor_shape_manager_v1_interface, 1));
    if (pointer_ && !cursorShapeDev_) {
      cursorShapeDev_ =
          wp_cursor_shape_manager_v1_get_pointer(cursorShapeMgr_, pointer_);
    }
  } else if (ifName == zxdg_output_manager_v1_interface.name) {
    xdgOutputMgr_ = static_cast<zxdg_output_manager_v1 *>(
        wl_registry_bind(registry_, name, &zxdg_output_manager_v1_interface,
                         std::min(version, 3u)));
    for (auto &o : outputs_) {
      if (!o->xdgOutput) {
        o->xdgOutput =
            zxdg_output_manager_v1_get_xdg_output(xdgOutputMgr_, o->output);
        zxdg_output_v1_add_listener(o->xdgOutput, &kXdgOutputListener, o.get());
      }
    }
  } else if (ifName == wl_output_interface.name) {
    auto out = std::make_unique<OutputInfo>();
    out->globalName = name;
    out->output = static_cast<wl_output *>(wl_registry_bind(
        registry_, name, &wl_output_interface, std::min(version, 4u)));
    wl_output_add_listener(out->output, &kOutputListener, out.get());
    if (xdgOutputMgr_) {
      out->xdgOutput =
          zxdg_output_manager_v1_get_xdg_output(xdgOutputMgr_, out->output);
      zxdg_output_v1_add_listener(out->xdgOutput, &kXdgOutputListener,
                                  out.get());
    }
    outputs_.push_back(std::move(out));
    if (onOutputsChanged)
      onOutputsChanged();
  }
}

void WaylandApp::onRegistryRemove(uint32_t name) {
  auto it = std::find_if(outputs_.begin(), outputs_.end(),
                         [&](const auto &o) { return o->globalName == name; });
  if (it != outputs_.end()) {
    if ((*it)->xdgOutput)
      zxdg_output_v1_destroy((*it)->xdgOutput);
    if ((*it)->output)
      wl_output_destroy((*it)->output);
    outputs_.erase(it);
    if (onOutputsChanged)
      onOutputsChanged();
  }
}

void WaylandApp::onSeatCapabilities(uint32_t caps) {
  if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer_) {
    pointer_ = wl_seat_get_pointer(seat_);
    wl_pointer_add_listener(pointer_, &kPointerListener, this);
    if (cursorShapeMgr_ && !cursorShapeDev_) {
      cursorShapeDev_ =
          wp_cursor_shape_manager_v1_get_pointer(cursorShapeMgr_, pointer_);
    }
  } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && pointer_) {
    if (cursorShapeDev_) {
      wp_cursor_shape_device_v1_destroy(cursorShapeDev_);
      cursorShapeDev_ = nullptr;
    }
    wl_pointer_destroy(pointer_);
    pointer_ = nullptr;
  }

  if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard_) {
    keyboard_ = wl_seat_get_keyboard(seat_);
    wl_keyboard_add_listener(keyboard_, &kKeyboardListener, this);
  } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && keyboard_) {
    wl_keyboard_destroy(keyboard_);
    keyboard_ = nullptr;
  }
}

void WaylandApp::onPointerEnter(wl_surface *surf, double x, double y,
                                uint32_t serial) {
  lastPointerEnterSerial_ = serial;
  lastPointerSerial_ = serial;
  lastCursorShape_ = 0;
  pointerX_ = x;
  pointerY_ = y;
  pointerFocus_ = findSurface(surf);
  setCursor(CursorKind::Default);
  if (pointerFocus_ && pointerFocus_->onPointerEnter) {
    pointerFocus_->onPointerEnter(x, y);
  }
}

void WaylandApp::onPointerLeave(wl_surface *surf) {
  LayerSurface *ls = findSurface(surf);
  if (ls && ls == pointerFocus_) {
    pointerFocus_ = nullptr;
    lastCursorShape_ = 0;
    if (ls->onPointerLeave)
      ls->onPointerLeave();
  }
}

void WaylandApp::onPointerMotion(double x, double y) {
  pointerX_ = x;
  pointerY_ = y;
  if (pointerFocus_ && pointerFocus_->onPointerMotion) {
    pointerFocus_->onPointerMotion(x, y, 0);
  }
}

void WaylandApp::onPointerButton(uint32_t serial, uint32_t button,
                                 uint32_t state) {
  lastPointerSerial_ = serial;
  if (pointerFocus_ && pointerFocus_->onPointerButton) {
    pointerFocus_->onPointerButton(button,
                                   state == WL_POINTER_BUTTON_STATE_PRESSED,
                                   pointerX_, pointerY_, serial);
  }
}

void WaylandApp::onPointerAxis(uint32_t axis, double value) {
  if (pointerFocus_ && pointerFocus_->onPointerAxis) {
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
      pointerFocus_->onPointerAxis(0.0, value);
    } else {
      pointerFocus_->onPointerAxis(value, 0.0);
    }
  }
}

void WaylandApp::setCursor(CursorKind kind) {
  if (!cursorShapeDev_ || lastPointerEnterSerial_ == 0)
    return;
  uint32_t shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
  switch (kind) {
  case CursorKind::Default:
    shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
    break;
  case CursorKind::Pointer:
    shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER;
    break;
  case CursorKind::IBeam:
    shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT;
    break;
  case CursorKind::SizeVer:
    shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE;
    break;
  case CursorKind::Grabbing:
    shape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRABBING;
    break;
  }
  if (shape == lastCursorShape_)
    return;
  lastCursorShape_ = shape;
  wp_cursor_shape_device_v1_set_shape(cursorShapeDev_, lastPointerEnterSerial_,
                                      shape);
}

void WaylandApp::onKeyboardKeymap(uint32_t format, int32_t fd, uint32_t size) {
  if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
    close(fd);
    return;
  }
  void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (map == MAP_FAILED) {
    close(fd);
    return;
  }
  if (xkbState_) {
    xkb_state_unref(xkbState_);
    xkbState_ = nullptr;
  }
  if (xkbKeymap_) {
    xkb_keymap_unref(xkbKeymap_);
    xkbKeymap_ = nullptr;
  }

  xkbKeymap_ = xkb_keymap_new_from_string(
      xkbCtx_, static_cast<const char *>(map), XKB_KEYMAP_FORMAT_TEXT_V1,
      XKB_KEYMAP_COMPILE_NO_FLAGS);
  munmap(map, size);
  close(fd);
  if (xkbKeymap_) {
    xkbState_ = xkb_state_new(xkbKeymap_);
  }
}

void WaylandApp::onKeyboardEnter(wl_surface *surf) {
  keyboardFocus_ = findSurface(surf);
  if (keyboardFocus_ && keyboardFocus_->onKeyboardFocus) {
    keyboardFocus_->onKeyboardFocus(true);
  }
}

void WaylandApp::onKeyboardLeave(wl_surface *surf) {
  LayerSurface *ls = findSurface(surf);
  if (ls && ls == keyboardFocus_) {
    keyboardFocus_ = nullptr;
    if (ls->onKeyboardFocus)
      ls->onKeyboardFocus(false);
  }
}

void WaylandApp::onKeyboardKey(uint32_t key, uint32_t state) {
  if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !xkbState_)
    return;
  xkb_keycode_t kc = key + 8;
  xkb_keysym_t sym = xkb_state_key_get_one_sym(xkbState_, kc);
  char buf[64];
  int len = xkb_state_key_get_utf8(xkbState_, kc, buf, sizeof(buf));
  std::string utf8 = (len > 0) ? std::string(buf, len) : "";

  if (keyboardFocus_ && keyboardFocus_->onKey) {
    keyboardFocus_->onKey(sym, currentMods_, utf8);
  }
}

void WaylandApp::onKeyboardModifiers(uint32_t dep, uint32_t lat, uint32_t lock,
                                     uint32_t grp) {
  if (xkbState_) {
    xkb_state_update_mask(xkbState_, dep, lat, lock, 0, 0, grp);
    currentMods_ = 0;
    if (xkb_state_mod_name_is_active(xkbState_, XKB_MOD_NAME_CTRL,
                                     XKB_STATE_MODS_EFFECTIVE) > 0)
      currentMods_ |= 1;
    if (xkb_state_mod_name_is_active(xkbState_, XKB_MOD_NAME_SHIFT,
                                     XKB_STATE_MODS_EFFECTIVE) > 0)
      currentMods_ |= 2;
  }
}

void WaylandApp::onToplevelNew(zwlr_foreign_toplevel_handle_v1 *handle) {
  auto info = std::make_shared<ToplevelInfo>();
  info->id = nextToplevelId_++;
  info->wlrHandle = handle;
  toplevels_.push_back(info);

  auto *ctx = new ToplevelCtx();
  ctx->app = this;
  ctx->handle = handle;
  ctx->info = info;
  zwlr_foreign_toplevel_handle_v1_add_listener(handle, &kToplevelHandleListener,
                                               ctx);
}

void ToplevelCloseBridge::closed(void *data,
                                 zwlr_foreign_toplevel_handle_v1 *h) {
  auto *ctx = static_cast<ToplevelCtx *>(data);
  uint64_t id = ctx->info->id;
  WaylandApp *app = ctx->app;
  zwlr_foreign_toplevel_handle_v1_destroy(h);
  delete ctx;
  app->handleToplevelRemoved(id);
}

void WaylandApp::handleToplevelRemoved(uint64_t id) {
  releaseWindowCapture(id);
  toplevels_.erase(std::remove_if(toplevels_.begin(), toplevels_.end(),
                                  [&](const auto &t) { return t->id == id; }),
                   toplevels_.end());
  if (onToplevelsChanged)
    onToplevelsChanged();
}

void WaylandApp::activateToplevel(uint64_t id) {
  auto tl = findToplevelById(id);
  if (!tl || !tl->wlrHandle || !seat_)
    return;
  auto *h = static_cast<zwlr_foreign_toplevel_handle_v1 *>(tl->wlrHandle);
  if (tl->minimized) {
    zwlr_foreign_toplevel_handle_v1_unset_minimized(h);
  }
  zwlr_foreign_toplevel_handle_v1_activate(h, seat_);
}

void WaylandApp::setToplevelMinimized(uint64_t id, bool minimized) {
  auto tl = findToplevelById(id);
  if (!tl || !tl->wlrHandle)
    return;
  auto *h = static_cast<zwlr_foreign_toplevel_handle_v1 *>(tl->wlrHandle);
  if (minimized)
    zwlr_foreign_toplevel_handle_v1_set_minimized(h);
  else
    zwlr_foreign_toplevel_handle_v1_unset_minimized(h);
}

void WaylandApp::closeToplevel(uint64_t id) {
  auto tl = findToplevelById(id);
  if (!tl || !tl->wlrHandle)
    return;
  zwlr_foreign_toplevel_handle_v1_close(
      static_cast<zwlr_foreign_toplevel_handle_v1 *>(tl->wlrHandle));
}

// =========================================================================
// Live Window Capture
// =========================================================================

void CaptureBridge::onBufferDone(void *data,
                                 hyprland_toplevel_export_frame_v1 *frame) {
  auto *cap = static_cast<WindowCaptureHandle *>(data);
  if (!cap->app || !cap->app->shm() || cap->width == 0 || cap->height == 0) {
    hyprland_toplevel_export_frame_v1_destroy(frame);
    cap->frame = nullptr;
    cap->inFlight = false;
    return;
  }
  if (cap->slot.width != static_cast<int>(cap->width) ||
      cap->slot.height != static_cast<int>(cap->height) ||
      cap->slot.stride != static_cast<int>(cap->stride)) {
    WaylandApp::destroyShmSlot(cap->slot);
    if (!WaylandApp::createShmSlot(
            cap->app->shm(), cap->slot, static_cast<int>(cap->width),
            static_cast<int>(cap->height), static_cast<int>(cap->stride),
            cap->format)) {
      hyprland_toplevel_export_frame_v1_destroy(frame);
      cap->frame = nullptr;
      cap->inFlight = false;
      return;
    }
  }
  hyprland_toplevel_export_frame_v1_copy(frame, cap->slot.buffer, 1);
}

void CaptureBridge::onReady(void *data,
                            hyprland_toplevel_export_frame_v1 *frame, uint32_t,
                            uint32_t, uint32_t) {
  auto *cap = static_cast<WindowCaptureHandle *>(data);
  cap->inFlight = false;
  if (cap->frame == frame) {
    hyprland_toplevel_export_frame_v1_destroy(frame);
    cap->frame = nullptr;
  }
  if (!cap->slot.data || cap->width == 0 || cap->height == 0)
    return;

  int w = static_cast<int>(cap->width);
  int h = static_cast<int>(cap->height);
  // Store downscaled thumbnail surface (~300x200 max) instead of multi-megabyte
  // full-window buffers
  double sc = std::min(
      {1.0, 300.0 / static_cast<double>(w), 200.0 / static_cast<double>(h)});
  int dw = std::max(1, static_cast<int>(std::round(w * sc)));
  int dh = std::max(1, static_cast<int>(std::round(h * sc)));

  if (cap->latestSurface &&
      (cairo_image_surface_get_width(cap->latestSurface) != dw ||
       cairo_image_surface_get_height(cap->latestSurface) != dh)) {
    cairo_surface_destroy(cap->latestSurface);
    cap->latestSurface = nullptr;
  }
  if (!cap->latestSurface) {
    cap->latestSurface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dw, dh);
  }

  cairo_surface_flush(cap->latestSurface);
  unsigned char *dst = cairo_image_surface_get_data(cap->latestSurface);
  int dStride = cairo_image_surface_get_stride(cap->latestSurface);
  const unsigned char *src = static_cast<const unsigned char *>(cap->slot.data);
  int sStride = static_cast<int>(cap->stride);
  bool swapRB = (cap->format == WL_SHM_FORMAT_ABGR8888 ||
                 cap->format == WL_SHM_FORMAT_XBGR8888);
  bool opaque = (cap->format == WL_SHM_FORMAT_XRGB8888 ||
                 cap->format == WL_SHM_FORMAT_XBGR8888);

  if (dw == w && dh == h) {
    for (int y = 0; y < h; ++y) {
      int srcY = cap->yInvert ? (h - 1 - y) : y;
      const uint32_t *sRow =
          reinterpret_cast<const uint32_t *>(src + srcY * sStride);
      uint32_t *dRow = reinterpret_cast<uint32_t *>(dst + y * dStride);
      if (!swapRB && !opaque) {
        std::memcpy(dRow, sRow, static_cast<size_t>(w) * 4);
      } else {
        for (int x = 0; x < w; ++x) {
          uint32_t p = sRow[x];
          if (swapRB) {
            p = (p & 0xff00ff00u) | ((p & 0x00ff0000u) >> 16) |
                ((p & 0x000000ffu) << 16);
          }
          if (opaque) {
            p |= 0xff000000u;
          }
          dRow[x] = p;
        }
      }
    }
  } else {
    int sxStep = std::clamp(w / dw, 1, 4);
    int syStep = std::clamp(h / dh, 1, 4);
    uint32_t sampleCount = static_cast<uint32_t>(sxStep * syStep);
    for (int dy = 0; dy < dh; ++dy) {
      int y0 = (dy * h) / dh;
      int y1 = ((dy + 1) * h) / dh;
      if (y1 <= y0)
        y1 = y0 + 1;
      uint32_t *dRow = reinterpret_cast<uint32_t *>(dst + dy * dStride);
      for (int dx = 0; dx < dw; ++dx) {
        int x0 = (dx * w) / dw;
        int x1 = ((dx + 1) * w) / dw;
        if (x1 <= x0)
          x1 = x0 + 1;
        uint32_t sa = 0, sr = 0, sg = 0, sb = 0;
        for (int j = 0; j < syStep; ++j) {
          int py = y0 + ((y1 - y0) * (2 * j + 1)) / (2 * syStep);
          py = std::clamp(py, 0, h - 1);
          int srcY = cap->yInvert ? (h - 1 - py) : py;
          const uint32_t *sRow =
              reinterpret_cast<const uint32_t *>(src + srcY * sStride);
          for (int i = 0; i < sxStep; ++i) {
            int px = x0 + ((x1 - x0) * (2 * i + 1)) / (2 * sxStep);
            px = std::clamp(px, 0, w - 1);
            uint32_t p = sRow[px];
            uint32_t a = opaque ? 255u : ((p >> 24) & 0xffu);
            uint32_t r = swapRB ? (p & 0xffu) : ((p >> 16) & 0xffu);
            uint32_t g = (p >> 8) & 0xffu;
            uint32_t b = swapRB ? ((p >> 16) & 0xffu) : (p & 0xffu);
            sa += a;
            sr += r;
            sg += g;
            sb += b;
          }
        }
        dRow[dx] = ((sa / sampleCount) << 24) | ((sr / sampleCount) << 16) |
                   ((sg / sampleCount) << 8) | (sb / sampleCount);
      }
    }
  }
  cairo_surface_mark_dirty(cap->latestSurface);
  if (cap->app && cap->app->onCaptureReady) {
    cap->app->onCaptureReady(cap->toplevelId);
  }
}

void WaylandApp::requestWindowCapture(uint64_t toplevelId, uint64_t nowMsVal) {
  if (!exportMgr_)
    return;
  auto tl = findToplevelById(toplevelId);
  if (!tl || !tl->wlrHandle)
    return;

  WindowCaptureHandle *cap = nullptr;
  for (auto &c : captures_) {
    if (c->toplevelId == toplevelId) {
      cap = c.get();
      break;
    }
  }
  if (!cap) {
    auto u = std::make_unique<WindowCaptureHandle>();
    u->toplevelId = toplevelId;
    u->app = this;
    cap = u.get();
    captures_.push_back(std::move(u));
  }

  if (cap->inFlight)
    return;
  if (cap->lastCaptureMs != 0 && (nowMsVal - cap->lastCaptureMs) < 125)
    return;

  cap->lastCaptureMs = nowMsVal;
  cap->inFlight = true;
  cap->frame =
      hyprland_toplevel_export_manager_v1_capture_toplevel_with_wlr_toplevel_handle(
          exportMgr_, 1,
          static_cast<zwlr_foreign_toplevel_handle_v1 *>(tl->wlrHandle));
  if (cap->frame) {
    hyprland_toplevel_export_frame_v1_add_listener(cap->frame,
                                                   &kExportFrameListener, cap);
  } else {
    cap->inFlight = false;
  }
}

cairo_surface_t *
WaylandApp::getWindowCaptureSurface(uint64_t toplevelId) const {
  for (const auto &c : captures_) {
    if (c->toplevelId == toplevelId)
      return c->latestSurface;
  }
  return nullptr;
}

void WaylandApp::releaseWindowCapture(uint64_t toplevelId) {
  auto it =
      std::find_if(captures_.begin(), captures_.end(),
                   [&](const auto &c) { return c->toplevelId == toplevelId; });
  if (it != captures_.end()) {
    if ((*it)->frame)
      hyprland_toplevel_export_frame_v1_destroy((*it)->frame);
    if ((*it)->latestSurface)
      cairo_surface_destroy((*it)->latestSurface);
    destroyShmSlot((*it)->slot);
    captures_.erase(it);
  }
}

void WaylandApp::pruneWindowCaptures(const std::vector<uint64_t> &keepIds) {
  bool removedAny = false;
  for (auto it = captures_.begin(); it != captures_.end();) {
    if (std::find(keepIds.begin(), keepIds.end(), (*it)->toplevelId) ==
        keepIds.end()) {
      if ((*it)->frame)
        hyprland_toplevel_export_frame_v1_destroy((*it)->frame);
      if ((*it)->latestSurface)
        cairo_surface_destroy((*it)->latestSurface);
      destroyShmSlot((*it)->slot);
      it = captures_.erase(it);
      removedAny = true;
    } else {
      ++it;
    }
  }
  if (removedAny)
    malloc_trim(0);
}

void WaylandApp::releaseAllWindowCaptures() {
  if (captures_.empty())
    return;
  for (auto &cap : captures_) {
    if (cap->frame)
      hyprland_toplevel_export_frame_v1_destroy(cap->frame);
    if (cap->latestSurface)
      cairo_surface_destroy(cap->latestSurface);
    destroyShmSlot(cap->slot);
  }
  captures_.clear();
  malloc_trim(0);
}

// =========================================================================
// Hyprland Focus Grab
// =========================================================================

void WaylandApp::startFocusGrab(const std::vector<wl_surface *> &surfaces,
                                std::function<void()> onCleared) {
  cleanupFocusGrab();
  if (!focusGrabMgr_ || surfaces.empty())
    return;
  onFocusGrabCleared_ = std::move(onCleared);
  activeFocusGrab_ = hyprland_focus_grab_manager_v1_create_grab(focusGrabMgr_);
  hyprland_focus_grab_v1_add_listener(activeFocusGrab_, &kFocusGrabListener,
                                      this);
  for (wl_surface *s : surfaces) {
    if (s)
      hyprland_focus_grab_v1_add_surface(activeFocusGrab_, s);
  }
  hyprland_focus_grab_v1_commit(activeFocusGrab_);
}

void WaylandApp::stopFocusGrab() { cleanupFocusGrab(); }

void WaylandApp::cleanupFocusGrab() {
  if (activeFocusGrab_) {
    hyprland_focus_grab_v1_destroy(activeFocusGrab_);
    activeFocusGrab_ = nullptr;
  }
  onFocusGrabCleared_ = nullptr;
}

// =========================================================================
// Incoming & Outgoing Drag and Drop
// =========================================================================

void WaylandApp::onDndOfferNew(wl_data_offer *offer) {
  if (!offer)
    return;
  wl_data_offer_add_listener(offer, &kDataOfferListener, this);
  offerHasUriList_ = false;
}

void WaylandApp::onDndEnter(wl_surface *surf, double x, double y,
                            wl_data_offer *offer, uint32_t serial) {
  if (dndPipeFd_ >= 0) {
    close(dndPipeFd_);
    dndPipeFd_ = -1;
  }
  if (currentOffer_ && currentOffer_ != offer) {
    wl_data_offer_destroy(currentOffer_);
  }
  currentOffer_ = offer;
  dndSurface_ = findSurface(surf);
  dndX_ = x;
  dndY_ = y;
  dndPipeBuf_.clear();
  dndUris_.clear();
  dndPendingDrop_ = false;
  dndEnteredSent_ = false;

  if (!offer)
    return;

  if (offerHasUriList_) {
    wl_data_offer_accept(offer, serial, "text/uri-list");
    wl_data_offer_set_actions(offer,
                              WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY |
                                  WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE |
                                  WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK,
                              WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);

    int pfd[2];
    if (pipe2(pfd, O_NONBLOCK | O_CLOEXEC) == 0) {
      wl_data_offer_receive(offer, "text/uri-list", pfd[1]);
      close(pfd[1]);
      dndPipeFd_ = pfd[0];
      flush();
    }
  } else {
    wl_data_offer_accept(offer, serial, nullptr);
  }
}

void WaylandApp::processDndPipe() {
  if (dndPipeFd_ < 0)
    return;
  char buf[4096];
  while (true) {
    ssize_t n = read(dndPipeFd_, buf, sizeof(buf));
    if (n > 0) {
      dndPipeBuf_.append(buf, n);
    } else if (n == 0) {
      finishDndRead();
      break;
    } else {
      break;
    }
  }
}

void WaylandApp::finishDndRead() {
  if (dndPipeFd_ >= 0) {
    close(dndPipeFd_);
    dndPipeFd_ = -1;
  }
  dndUris_ = parseUriList(dndPipeBuf_);
  if (dndSurface_) {
    if (!dndEnteredSent_) {
      dndEnteredSent_ = true;
      if (dndSurface_->onDndEnter) {
        dndSurface_->onDndEnter(dndX_, dndY_, dndUris_);
      }
    }
    if (dndPendingDrop_) {
      dndPendingDrop_ = false;
      if (dndSurface_->onDndDrop) {
        dndSurface_->onDndDrop(dndX_, dndY_, dndUris_);
      }
      if (currentOffer_) {
        wl_data_offer_finish(currentOffer_);
        wl_data_offer_destroy(currentOffer_);
        currentOffer_ = nullptr;
      }
      dndSurface_ = nullptr;
    }
  }
}

void WaylandApp::onDndMotion(double x, double y) {
  dndX_ = x;
  dndY_ = y;
  if (dndSurface_ && dndEnteredSent_ && dndSurface_->onDndMotion) {
    dndSurface_->onDndMotion(x, y);
  }
}

void WaylandApp::onDndLeave() {
  if (dndPendingDrop_)
    return; // wait for pipe read to finish drop
  if (dndPipeFd_ >= 0) {
    close(dndPipeFd_);
    dndPipeFd_ = -1;
  }
  if (dndSurface_ && dndEnteredSent_ && dndSurface_->onDndLeave) {
    dndSurface_->onDndLeave();
  }
  dndSurface_ = nullptr;
  dndEnteredSent_ = false;
  dndUris_.clear();
  if (currentOffer_) {
    wl_data_offer_destroy(currentOffer_);
    currentOffer_ = nullptr;
  }
}

void WaylandApp::onDndDrop() {
  if (!currentOffer_)
    return;
  if (dndPipeFd_ >= 0) {
    // Still reading pipe from enter
    dndPendingDrop_ = true;
    return;
  }
  if (dndUris_.empty() && offerHasUriList_) {
    int pfd[2];
    if (pipe2(pfd, O_NONBLOCK | O_CLOEXEC) == 0) {
      wl_data_offer_receive(currentOffer_, "text/uri-list", pfd[1]);
      close(pfd[1]);
      dndPipeFd_ = pfd[0];
      dndPendingDrop_ = true;
      flush();
      return;
    }
  }
  if (dndSurface_ && dndSurface_->onDndDrop) {
    dndSurface_->onDndDrop(dndX_, dndY_, dndUris_);
  }
  wl_data_offer_finish(currentOffer_);
  wl_data_offer_destroy(currentOffer_);
  currentOffer_ = nullptr;
  dndSurface_ = nullptr;
  dndEnteredSent_ = false;
}

void WaylandApp::startOutgoingDrag(wl_surface *originSurface,
                                   const std::string &uriList,
                                   const std::string &gnomeCopiedFiles,
                                   cairo_surface_t *iconSurf) {
  if (!dataDeviceMgr_ || !dataDevice_ || !originSurface ||
      lastPointerSerial_ == 0)
    return;
  onOutgoingSourceEnd();

  outgoingUriList_ = uriList;
  outgoingGnomeFiles_ = gnomeCopiedFiles;
  outgoingSource_ = wl_data_device_manager_create_data_source(dataDeviceMgr_);
  wl_data_source_add_listener(outgoingSource_, &kDataSourceListener, this);
  wl_data_source_offer(outgoingSource_, "text/uri-list");
  wl_data_source_offer(outgoingSource_, "x-special/gnome-copied-files");
  wl_data_source_set_actions(outgoingSource_,
                             WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY |
                                 WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE |
                                 WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK);

  if (iconSurf && compositor_ && shm_) {
    int iw = cairo_image_surface_get_width(iconSurf);
    int ih = cairo_image_surface_get_height(iconSurf);
    int iconStride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, iw);
    if (iw > 0 && ih > 0 && iconStride > 0 &&
        createShmSlot(shm_, outgoingIconSlot_, iw, ih, iconStride,
                      WL_SHM_FORMAT_ARGB8888)) {
      cairo_surface_flush(iconSurf);
      const unsigned char *src = cairo_image_surface_get_data(iconSurf);
      int sStride = cairo_image_surface_get_stride(iconSurf);
      unsigned char *dst = static_cast<unsigned char *>(outgoingIconSlot_.data);
      for (int y = 0; y < ih; ++y) {
        std::memcpy(dst + y * outgoingIconSlot_.stride, src + y * sStride,
                    static_cast<size_t>(iw) * 4);
      }
      outgoingIconSurf_ = wl_compositor_create_surface(compositor_);
      wl_surface_attach(outgoingIconSurf_, outgoingIconSlot_.buffer, 0, 0);
      wl_surface_damage_buffer(outgoingIconSurf_, 0, 0, iw, ih);
      wl_surface_commit(outgoingIconSurf_);
    }
  }

  wl_data_device_start_drag(dataDevice_, outgoingSource_, originSurface,
                            outgoingIconSurf_, lastPointerSerial_);
  flush();
}

void WaylandApp::onOutgoingSourceSend(const char *mime, int32_t fd) {
  if (fd < 0)
    return;
  std::string payload;
  if (mime && std::strcmp(mime, "x-special/gnome-copied-files") == 0) {
    payload = outgoingGnomeFiles_;
  } else {
    payload = outgoingUriList_;
  }
  size_t sent = 0;
  while (sent < payload.size()) {
    ssize_t n = write(fd, payload.data() + sent, payload.size() - sent);
    if (n <= 0)
      break;
    sent += static_cast<size_t>(n);
  }
  close(fd);
}

void WaylandApp::onOutgoingSourceEnd() {
  if (outgoingSource_) {
    wl_data_source_destroy(outgoingSource_);
    outgoingSource_ = nullptr;
  }
  if (outgoingIconSurf_) {
    wl_surface_destroy(outgoingIconSurf_);
    outgoingIconSurf_ = nullptr;
  }
  destroyShmSlot(outgoingIconSlot_);
}

} // namespace ldock

#include "ui/DockWindow.hpp"
#include "ui/CairoHelpers.hpp"
#include "wayland/WlrLayerShellProtocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <linux/input-event-codes.h>
#include <malloc.h>
#include <unordered_set>

namespace fs = std::filesystem;

namespace ldock::ui {

static std::string
extractSingleLocalPath(const std::vector<std::string> &uris) {
  if (uris.size() != 1)
    return "";
  std::string p = uris[0];
  if (p.rfind("file://", 0) == 0)
    p = p.substr(7);
  std::string decoded;
  decoded.reserve(p.size());
  for (size_t i = 0; i < p.size(); ++i) {
    if (p[i] == '%' && i + 2 < p.size()) {
      char hex[3] = {p[i + 1], p[i + 2], '\0'};
      int v = 0;
      if (std::sscanf(hex, "%x", &v) == 1) {
        decoded.push_back(static_cast<char>(v));
        i += 2;
        continue;
      }
    }
    decoded.push_back(p[i]);
  }
  while (decoded.size() > 1 && decoded.back() == '/')
    decoded.pop_back();
  return decoded;
}

static std::string decodeUriToPath(const std::string &uri) {
  return extractSingleLocalPath({uri});
}

DockWindow::DockWindow(WaylandApp &wl, ConfigManager &cfg, IconTheme &icons,
                       DesktopEntries &desktop, TaskbarApps &taskbar,
                       HyprlandClient &hypr, ProgressTracker &progress,
                       OutputInfo *output)
    : wl_(wl), cfg_(cfg), icons_(icons), desktop_(desktop), taskbar_(taskbar),
      hypr_(hypr), progress_(progress), output_(output), dockSurface_(wl),
      dragOverlaySurface_(wl), previewPopup_(wl, cfg, icons, desktop),
      contextMenu_(wl, cfg, icons, desktop, taskbar, hypr),
      folderPopup_(wl, cfg, icons, taskbar) {

  outputName_ = output ? output->name : "";
  startupMs_ = WaylandApp::nowMs();
  pinned_ = cfg_.config().pinnedOnStartup;
  dragDockHeight_ = cfg_.config().height;
  effectiveHeightAnim_.setImmediate(cfg_.config().height);

  double sw = 0.0;
  const auto &st = cfg_.config().searchStyle;
  double scale = cfg_.config().height / 56.0;
  if (st == "icon")
    sw = 42.0 * scale + (cfg_.config().squircleTiles ? 2.0 : 4.0) * scale;
  else if (st == "pill")
    sw = 146.0 * scale;
  else if (st == "input")
    sw = 210.0 * scale;
  searchWidthAnim_.setImmediate(sw);
  appsExtraWidthAnim_.setImmediate(0.0);
  pinHeightAnim_.setImmediate(35.0 * scale);

  dockSurface_.onRender = [this](cairo_t *cr, int w, int h) {
    renderDock(cr, w, h);
  };
  dockSurface_.onConfigured = [this](int, int) {
    cachedSurfBottomOffset_ =
        hypr_.layerBottomOffset(outputName_, "logical-dock");
    updateInputRegionAndExclusiveZone();
    dockSurface_.requestFrame();
  };
  dockSurface_.onPointerEnter = [this](double x, double y) {
    handlePointerEnter(x, y);
  };
  dockSurface_.onPointerLeave = [this]() { handlePointerLeave(); };
  dockSurface_.onPointerMotion = [this](double x, double y, uint32_t) {
    handlePointerMotion(x, y);
  };
  dockSurface_.onPointerButton = [this](uint32_t btn, bool pressed, double x,
                                        double y, uint32_t) {
    handlePointerButton(btn, pressed, x, y);
  };
  dockSurface_.onDndEnter = [this](double x, double y,
                                   const std::vector<std::string> &uris) {
    handleDndEnter(x, y, uris);
  };
  dockSurface_.onDndMotion = [this](double x, double y) {
    handleDndMotion(x, y);
  };
  dockSurface_.onDndLeave = [this]() { handleDndLeave(); };
  dockSurface_.onDndDrop = [this](double x, double y,
                                  const std::vector<std::string> &uris) {
    handleDndDrop(x, y, uris);
  };

  dragOverlaySurface_.onRender = [this](cairo_t *cr, int w, int h) {
    renderDragOverlay(cr, w, h);
  };

  previewPopup_.onVisibilityChanged = [this]() {
    updateTooltipState(WaylandApp::nowMs());
    requestRedraw();
  };
  contextMenu_.onVisibilityChanged = [this]() {
    updateTooltipState(WaylandApp::nowMs());
    requestRedraw();
  };
  contextMenu_.onModelChanged = [this]() {
    uint64_t now = WaylandApp::nowMs();
    taskbar_.rebuild(wl_.toplevels(), now);
    onModelUpdated(now);
  };
  contextMenu_.onBrowseFolderRequested = [this](
                                             const std::string &folderAppId) {
    std::vector<LayoutSlot> slots;
    double bgX, bgW, bgY, bgH, appsX, appsW;
    computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);
    for (const auto &s : slots) {
      if (s.kind == LayoutSlot::Kind::AppEntry &&
          s.entry.appId == folderAppId) {
        double anchorY = popupAnchorYFromBottom(true);
        folderPopup_.openForFolder(wlOutput(), slotScreenCenterX(s), anchorY,
                                   folderAppId, WaylandApp::nowMs());
        break;
      }
    }
  };
  folderPopup_.onVisibilityChanged = [this]() {
    uint64_t now = WaylandApp::nowMs();
    syncIndicatorAnimations(now);
    updateTooltipState(now);
    requestRedraw();
  };

  createSurface();
}

DockWindow::~DockWindow() {
  previewPopup_.onVisibilityChanged = nullptr;
  contextMenu_.onVisibilityChanged = nullptr;
  contextMenu_.onModelChanged = nullptr;
  contextMenu_.onBrowseFolderRequested = nullptr;
  folderPopup_.onVisibilityChanged = nullptr;
  dockSurface_.onRender = nullptr;
  dockSurface_.onConfigured = nullptr;
  dragOverlaySurface_.onRender = nullptr;

  previewPopup_.hideImmediate();
  contextMenu_.hideImmediate();
  folderPopup_.hideImmediate();
  dragOverlaySurface_.destroy();
  dockSurface_.destroy();
}

void DockWindow::computeDesiredSurfaceSize(int &outW, int &outH) const {
  const auto &theme = cfg_.theme();
  std::vector<LayoutSlot> curSlots, tgtSlots;
  double bgX = 0, curBgW = 0, tgtBgW = 0, bgY = 0, bgH = 0, appsX = 0,
         appsW = 0;
  computeSlots(curSlots, bgX, curBgW, bgY, bgH, appsX, appsW, false);
  computeSlots(tgtSlots, bgX, tgtBgW, bgY, bgH, appsX, appsW, true);
  double maxBgW = std::max(curBgW, tgtBgW);

  int scrW = (output_ && output_->width > 0) ? output_->width : 1920;
  int rawW = static_cast<int>(std::ceil(maxBgW + 64.0));
  int quantW = ((rawW + 63) / 64) * 64;
  outW = std::min(scrW, std::max(320, quantW));

  double maxH =
      (isResizingDock_ || effectiveHeightAnim_.running())
          ? 96.0
          : std::max(effectiveDockHeight(), effectiveHeightAnim_.target());
  outH = static_cast<int>(std::ceil(maxH + kDockElevation +
                                    theme.hyprlandGapsOut + kSurfaceTopExtra));
}

void DockWindow::syncSurfaceSize() {
  if (!dockSurface_.isCreated())
    return;
  int targetW = 0, targetH = 0;
  computeDesiredSurfaceSize(targetW, targetH);
  if (targetW != targetDockSurfW_ || targetH != targetDockSurfH_) {
    targetDockSurfW_ = targetW;
    targetDockSurfH_ = targetH;
    dockSurface_.setSize(targetW, targetH);
    dockSurface_.commitState();
  }
}

double DockWindow::slotScreenCenterX(const LayoutSlot &s) const {
  int scrW =
      (output_ && output_->width > 0) ? output_->width : dockSurface_.width();
  int surfW = dockSurface_.width() > 0 ? dockSurface_.width() : scrW;
  double originX = (scrW - surfW) * 0.5;
  return originX + s.rect.x + s.rect.w * 0.5;
}

void DockWindow::createSurface() {
  computeDesiredSurfaceSize(targetDockSurfW_, targetDockSurfH_);
  uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
  dockSurface_.create(wlOutput(), ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, anchor,
                      targetDockSurfW_, targetDockSurfH_, "logical-dock",
                      ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
  updateInputRegionAndExclusiveZone();
}

double DockWindow::effectiveDockHeight() const {
  return isResizingDock_ ? dragDockHeight_ : effectiveHeightAnim_.value();
}

double DockWindow::dockScale() const { return effectiveDockHeight() / 56.0; }

double DockWindow::slotWidth() const {
  double scale = dockScale();
  double tileW = (cfg_.config().squircleTiles ? 44.0 : 46.0) * scale;
  return tileW + 2.0 * scale;
}

double DockWindow::popupAnchorYFromBottom(bool refreshOffset) {
  if (refreshOffset) {
    cachedSurfBottomOffset_ =
        hypr_.layerBottomOffset(outputName_, "logical-dock");
  }
  return static_cast<double>(cachedSurfBottomOffset_) + effectiveDockHeight() +
         cfg_.theme().hyprlandGapsOut;
}

bool DockWindow::computeRevealTarget(double &outTargetBottomOffset) const {
  const auto &cfg = cfg_.config();
  const auto &theme = cfg_.theme();
  bool fs = hypr_.monitorHasFullscreen(outputName_);
  bool hideForFs = fs && cfg.hideWhenFullscreen;
  bool allowHover = cfg.hoverToReveal || hideForFs;
  bool hoverReveal = allowHover && (dockHovered_ || dndHoveringDock_);
  bool interactionReveal =
      previewPopup_.isVisible() || contextMenu_.isVisible() ||
      folderPopup_.isVisible() || externalFolderDragActive_ ||
      dragSourceIndex_ != -1 || isResizingDock_;

  bool anyActiveToplevel = false;
  for (const auto &tl : wl_.toplevels()) {
    if (tl && tl->activated) {
      anyActiveToplevel = true;
      break;
    }
  }
  bool reveal = hideForFs ? (hoverReveal || interactionReveal)
                          : (pinned_ || hoverReveal || interactionReveal ||
                             !anyActiveToplevel);

  double activeH =
      effectiveDockHeight() + kDockElevation + theme.hyprlandGapsOut;
  outTargetBottomOffset =
      reveal
          ? 0.0
          : (allowHover ? (activeH - cfg.hoverRegionHeight) : (activeH + 1.0));
  return reveal;
}

bool DockWindow::isRevealedOnScreen() const {
  double targetOffset = 0.0;
  if (computeRevealTarget(targetOffset))
    return true;
  double activeH =
      effectiveDockHeight() + kDockElevation + cfg_.theme().hyprlandGapsOut;
  double hiddenThreshold = activeH - cfg_.config().hoverRegionHeight - 1.0;
  return bottomMarginAnim_.running() ||
         (bottomMarginAnim_.value() < hiddenThreshold);
}

double DockWindow::getVisualShiftForIndex(int dockIdx) const {
  if (dockIdx < 0)
    return 0.0;
  double sw = slotWidth();
  if (externalFolderDragActive_ && externalFolderInsertIndex_ >= 0) {
    return (dockIdx >= externalFolderInsertIndex_) ? sw : 0.0;
  }
  if (dragSourceIndex_ != -1 && dragOutsideDock_) {
    if (dockIdx > dragSourceIndex_)
      return -sw;
    return 0.0;
  }
  if (dragSourceIndex_ == -1 || dragTargetIndex_ == -1 ||
      dockIdx == dragSourceIndex_) {
    return 0.0;
  }
  if (dragSourceIndex_ < dragTargetIndex_) {
    if (dockIdx > dragSourceIndex_ && dockIdx <= dragTargetIndex_)
      return -sw;
  } else if (dragSourceIndex_ > dragTargetIndex_) {
    if (dockIdx >= dragTargetIndex_ && dockIdx < dragSourceIndex_)
      return sw;
  }
  return 0.0;
}

void DockWindow::syncAppsExtraWidth(uint64_t nowMs, double durationMs,
                                    EasingType easing) {
  double targetExtra = 0.0;
  if (externalFolderDragActive_) {
    targetExtra = slotWidth();
  } else if (dragOutsideDock_ && dragSourceIndex_ != -1) {
    targetExtra = -slotWidth();
  }
  if (isResizingDock_) {
    appsExtraWidthAnim_.setImmediate(targetExtra);
  } else if (std::abs(appsExtraWidthAnim_.target() - targetExtra) > 0.2) {
    appsExtraWidthAnim_.animateTo(targetExtra, durationMs, easing, nowMs);
  }
}

DockWindow::ButtonAnimState &DockWindow::animForKey(const std::string &key,
                                                    int index, uint64_t nowMs) {
  auto &st = animStates_[key];
  if (!st.initialized) {
    st.initialized = true;
    double delay = (startupStaggerActive_ && index >= 0)
                       ? std::min((index + 1) * 48.0, 700.0)
                       : 0.0;
    if (key == "__apps__")
      delay = startupStaggerActive_ ? 24.0 : 0.0;
    st.entranceY.animateFromTo(40.0, 0.0, 260.0, EasingType::OutCubic, nowMs,
                               delay);
    st.entranceOpacity.animateFromTo(0.0, 1.0, 220.0, EasingType::OutCubic,
                                     nowMs, delay);
    st.entranceScale.animateFromTo(0.88, 1.0, 260.0, EasingType::OutCubic,
                                   nowMs, delay);
    st.shiftX.setImmediate(0.0);
    st.iconY.setImmediate(0.0);
    st.iconScale.setImmediate(1.0);
  }
  return st;
}

void DockWindow::syncIndicatorAnimations(uint64_t nowMs) {
  const auto &entries = taskbar_.dockEntries();
  for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
    const auto &e = entries[i];
    if (e.appId == "SEPARATOR")
      continue;
    auto &st = animForKey(e.appId, i, nowMs);

    bool isFolder = TaskbarApps::isFolder(e.appId);
    bool isFolderOpen = isFolder && (folderPopup_.activeAppId() == e.appId);
    bool appIsActive = false;
    for (const auto &tl : e.toplevels) {
      if (tl && tl->activated) {
        appIsActive = true;
        break;
      }
    }
    int count = std::min(3, static_cast<int>(e.toplevels.size()));
    bool activeDot = appIsActive || isFolderOpen;

    if (!st.indicatorInitialized) {
      st.indicatorInitialized = true;
      st.prevDotCount = count;
      if (startupStaggerActive_) {
        st.folderBarWidth.setImmediate(isFolderOpen ? 16.0 : 0.0);
        st.squircleDotSize.setImmediate(activeDot ? 5.0 : 4.0);
        st.squircleDotActive.setImmediate(activeDot ? 1.0 : 0.0);
        for (int di = 0; di < 3; ++di) {
          if (di < count) {
            bool act =
                e.toplevels[di]->activated || (appIsActive && count == 1);
            st.dotWidth[di].setImmediate(act ? 16.0 : 6.0);
            st.dotActive[di].setImmediate(act ? 1.0 : 0.0);
          } else {
            st.dotWidth[di].setImmediate(0.0);
            st.dotActive[di].setImmediate(0.0);
          }
        }
        continue;
      } else {
        st.folderBarWidth.setImmediate(0.0);
        st.squircleDotSize.setImmediate(4.0);
        st.squircleDotActive.setImmediate(0.0);
        for (int di = 0; di < 3; ++di) {
          st.dotWidth[di].setImmediate(0.0);
          st.dotActive[di].setImmediate(0.0);
        }
      }
    }

    st.folderBarWidth.animateTo(isFolderOpen ? 16.0 : 0.0, 180.0,
                                EasingType::OutCubic, nowMs);
    st.squircleDotSize.animateTo(activeDot ? 5.0 : 4.0, 160.0,
                                 EasingType::OutCubic, nowMs);
    st.squircleDotActive.animateTo(activeDot ? 1.0 : 0.0, 160.0,
                                   EasingType::OutCubic, nowMs);

    for (int di = 0; di < 3; ++di) {
      if (di < count) {
        bool act = e.toplevels[di]->activated || (appIsActive && count == 1);
        double targetW = act ? 16.0 : 6.0;
        st.dotWidth[di].animateTo(targetW, 180.0, EasingType::OutCubic, nowMs);
        st.dotActive[di].animateTo(act ? 1.0 : 0.0, 160.0, EasingType::OutCubic,
                                   nowMs);
      } else {
        st.dotWidth[di].animateTo(0.0, 180.0, EasingType::OutCubic, nowMs);
        st.dotActive[di].animateTo(0.0, 160.0, EasingType::OutCubic, nowMs);
      }
    }
    st.prevDotCount = count;
  }
}

bool DockWindow::syncProgressAnimations(uint64_t nowMs) {
  bool changed = false;
  bool hasIndet = false;
  const auto &entries = taskbar_.dockEntries();
  for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
    const auto &e = entries[i];
    if (e.appId == "SEPARATOR")
      continue;
    auto &st = animForKey(e.appId, i, nowMs);
    bool isFolder = TaskbarApps::isFolder(e.appId);
    auto de = !isFolder ? desktop_.heuristicLookup(e.appId) : nullptr;
    ProgressInfo pi = progress_.getProgress(e, de ? de->id : "");
    if (pi != st.lastProgress) {
      st.lastProgress = pi;
      changed = true;
    }
    if (pi.active) {
      if (pi.indeterminate || pi.progress < 0.0) {
        hasIndet = true;
      } else {
        double frac = std::clamp(pi.progress, 0.0, 1.0);
        if (std::abs(st.progressWidth.target() - frac) > 0.005) {
          st.progressWidth.animateTo(frac, 200.0, EasingType::OutCubic, nowMs);
          changed = true;
        }
      }
    } else if (st.progressWidth.target() != 0.0) {
      st.progressWidth.setImmediate(0.0);
    }
  }
  if (hasIndet != hasIndeterminateProgress_) {
    hasIndeterminateProgress_ = hasIndet;
    changed = true;
  }
  return changed;
}

void DockWindow::updateTooltipState(uint64_t nowMs) {
  std::string nextKey;
  std::string nextText;
  double nextCenterX = tooltipCenterX_;

  bool allowTooltip = dockHovered_ && !dndHoveringDock_ && !isDraggingApp_ &&
                      !isResizingDock_ && dragSourceIndex_ == -1 &&
                      !contextMenu_.isShowing() && !folderPopup_.isShowing() &&
                      !externalFolderDragActive_;

  if (allowTooltip) {
    std::vector<LayoutSlot> slots;
    double bgX, bgW, bgY, bgH, appsX, appsW;
    computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);

    if (searchHovered_ && cfg_.config().searchStyle == "icon") {
      for (const auto &s : slots) {
        if (s.kind == LayoutSlot::Kind::Search) {
          nextKey = "__search__";
          nextText = tooltipForSlot(s);
          nextCenterX = s.rect.x + s.rect.w * 0.5;
          break;
        }
      }
    } else if (!hoveredKey_.empty()) {
      for (const auto &s : slots) {
        bool matchApps =
            (s.kind == LayoutSlot::Kind::Apps && hoveredKey_ == "__apps__");
        bool matchApp =
            (s.kind == LayoutSlot::Kind::AppEntry &&
             s.entry.appId != "SEPARATOR" && s.entry.appId == hoveredKey_);
        if (!matchApps && !matchApp)
          continue;

        bool hasWindows = !s.entry.toplevels.empty();
        bool isFolderOpen = TaskbarApps::isFolder(s.entry.appId) &&
                            (folderPopup_.activeAppId() == s.entry.appId);
        if (!hasWindows && !isFolderOpen) {
          nextKey = hoveredKey_;
          nextText = tooltipForSlot(s);
          nextCenterX = s.rect.x + s.rect.w * 0.5;
        }
        break;
      }
    }
  }

  if (!nextKey.empty() && !nextText.empty()) {
    if (nextKey != tooltipSlotKey_ && tooltipProgress_.value() < 0.05) {
      tooltipProgress_.setImmediate(0.0);
    }
    tooltipSlotKey_ = nextKey;
    tooltipText_ = nextText;
    tooltipCenterX_ = nextCenterX;
    tooltipProgress_.animateTo(1.0, 200.0, EasingType::ExpressiveEffects,
                               nowMs);
  } else {
    tooltipSlotKey_.clear();
    tooltipProgress_.animateTo(0.0, 200.0, EasingType::ExpressiveEffects,
                               nowMs);
  }
}

void DockWindow::onModelUpdated(uint64_t nowMs) {
  const auto &entries = taskbar_.dockEntries();
  std::unordered_set<std::string> activeKeys;
  activeKeys.reserve(entries.size() + 1);
  activeKeys.insert("__apps__");
  for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
    if (entries[i].appId == "SEPARATOR")
      continue;
    activeKeys.insert(entries[i].appId);
    auto &st = animForKey(entries[i].appId, i, nowMs);
    double targetShift = getVisualShiftForIndex(i);
    if (isDraggingApp_ && dragSourceIndex_ == i) {
      st.shiftX.setImmediate(0.0);
    } else {
      st.shiftX.animateTo(targetShift, 140.0, EasingType::OutCubic, nowMs);
    }
  }

  for (auto it = animStates_.begin(); it != animStates_.end();) {
    if (activeKeys.find(it->first) == activeKeys.end()) {
      it = animStates_.erase(it);
    } else {
      ++it;
    }
  }

  syncAppsExtraWidth(nowMs);
  syncIndicatorAnimations(nowMs);
  syncProgressAnimations(nowMs);
  updateTooltipState(nowMs);
  syncSurfaceSize();
  updateInputRegionAndExclusiveZone();

  if (previewPopup_.isShowing()) {
    bool found = false;
    std::vector<LayoutSlot> slots;
    double bgX, bgW, bgY, bgH, appsX, appsW;
    computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);
    for (const auto &s : slots) {
      if (s.kind == LayoutSlot::Kind::AppEntry &&
          s.entry.appId == previewPopup_.appId()) {
        double anchorY = popupAnchorYFromBottom(false);
        previewPopup_.updateAnchorAndEntry(slotScreenCenterX(s), anchorY,
                                           s.entry);
        found = true;
        break;
      }
    }
    if (!found)
      previewPopup_.hideImmediate();
  }
  dockSurface_.requestFrame();
}

void DockWindow::onToplevelTitleChanged(
    const std::shared_ptr<ToplevelInfo> &tl) {
  if (!tl)
    return;
  previewPopup_.onToplevelTitleChanged(tl->id, tl->title);

  bool relevant = false;
  for (const auto &e : taskbar_.dockEntries()) {
    for (const auto &etl : e.toplevels) {
      if (etl.get() == tl.get()) {
        relevant = true;
        break;
      }
    }
    if (relevant)
      break;
  }
  if (relevant) {
    uint64_t now = WaylandApp::nowMs();
    if (syncProgressAnimations(now) && isRevealedOnScreen()) {
      dockSurface_.requestFrame();
    }
  }
}

void DockWindow::onProgressUpdated(uint64_t nowMs) {
  if (syncProgressAnimations(nowMs) && isRevealedOnScreen()) {
    dockSurface_.requestFrame();
  }
}

void DockWindow::onConfigOrThemeChanged(uint64_t nowMs) {
  const auto &cfg = cfg_.config();
  if (!isResizingDock_) {
    effectiveHeightAnim_.animateTo(cfg.height, 160.0, EasingType::OutCubic,
                                   nowMs);
  }
  double scale = cfg.height / 56.0;
  double sw = 0.0;
  if (cfg.searchStyle == "icon")
    sw = 42.0 * scale + (cfg.squircleTiles ? 2.0 : 4.0) * scale;
  else if (cfg.searchStyle == "pill")
    sw = 146.0 * scale;
  else if (cfg.searchStyle == "input")
    sw = 210.0 * scale;
  searchWidthAnim_.animateTo(sw, 200.0, EasingType::OutCubic, nowMs);

  folderPopup_.invalidateChromeCache();

  syncSurfaceSize();
  updateInputRegionAndExclusiveZone();
  dockSurface_.requestFrame();
}

void DockWindow::computeSlots(std::vector<LayoutSlot> &outSlots,
                              double &outDockBgX, double &outDockBgW,
                              double &outDockBgY, double &outDockBgH,
                              double &outAppsStartX, double &outAppsW,
                              bool useTargetWidths) const {
  outSlots.clear();
  const auto &cfg = cfg_.config();
  const auto &theme = cfg_.theme();
  double scale = dockScale();
  double pad = 5.0 * scale;
  double rowSpacing = 3.0 * scale;
  double tileSize = 42.0 * scale;
  bool squircle = cfg.squircleTiles;

  int surfW = dockSurface_.width() > 0 ? dockSurface_.width()
                                       : (output_ ? output_->width : 1920);
  int surfH = dockSurface_.height() > 0 ? dockSurface_.height() : 161;

  double activeH =
      effectiveDockHeight() + kDockElevation + theme.hyprlandGapsOut;
  double dockAreaY = surfH - activeH + bottomMarginAnim_.value();
  outDockBgY = dockAreaY + kDockElevation;
  outDockBgH = effectiveDockHeight();

  // Compute exact content widths
  double pinW = 35.0 * scale;
  double sepW = 9.0 * scale;
  double appsBtnW = tileSize + (squircle ? 2.0 : 4.0) * scale;
  double searchW = (isResizingDock_ || useTargetWidths)
                       ? searchWidthAnim_.target()
                       : searchWidthAnim_.value();

  const auto &entries = taskbar_.dockEntries();
  outSlots.reserve(entries.size() + 4);
  bool hasPinned = !cfg.pinnedApps.empty();
  double appsListW = 0.0;
  int visApps = 0;
  for (const auto &e : entries) {
    bool isSep = (e.appId == "SEPARATOR");
    if (isSep && !hasPinned)
      continue;
    appsListW +=
        isSep ? (9.0 * scale) : (tileSize + (squircle ? 2.0 : 4.0) * scale);
    visApps++;
  }
  if (visApps > 1)
    appsListW += (visApps - 1) * (2.0 * scale);
  double extraW = (isResizingDock_ || useTargetWidths)
                      ? appsExtraWidthAnim_.target()
                      : appsExtraWidthAnim_.value();
  appsListW = std::max(0.0, appsListW + extraW);

  double rowW = pinW + rowSpacing + sepW + rowSpacing + appsBtnW;
  if (searchW > 0.5)
    rowW += rowSpacing + searchW;
  if (appsListW > 0.5)
    rowW += rowSpacing + appsListW;

  outDockBgW = rowW + pad * 2.0;
  outDockBgX = (surfW - outDockBgW) * 0.5;

  double curX = outDockBgX + pad;

  // 1. Pin button
  {
    LayoutSlot s;
    s.kind = LayoutSlot::Kind::Pin;
    double ph = pinHeightAnim_.value();
    s.rect = {curX, outDockBgY + (outDockBgH - ph) * 0.5, pinW, ph};
    s.baseX = s.rect.x;
    outSlots.push_back(s);
    curX += pinW + rowSpacing;
  }

  // 2. Separator / resize handle
  {
    LayoutSlot s;
    s.kind = LayoutSlot::Kind::DockResizeSep;
    double sepMargin = pad + theme.roundingNormal * scale;
    s.rect = {curX, outDockBgY + sepMargin, sepW,
              std::max(8.0, outDockBgH - sepMargin * 2.0)};
    s.baseX = s.rect.x;
    outSlots.push_back(s);
    curX += sepW + rowSpacing;
  }

  // 3. Apps button
  {
    LayoutSlot s;
    s.kind = LayoutSlot::Kind::Apps;
    s.entry.appId = "apps";
    s.entry.pinned = true;
    s.rect = {curX, outDockBgY, appsBtnW, outDockBgH};
    s.baseX = s.rect.x;
    outSlots.push_back(s);
    curX += appsBtnW + rowSpacing;
  }

  // 4. Search widget
  if (searchW > 0.5) {
    LayoutSlot s;
    s.kind = LayoutSlot::Kind::Search;
    s.rect = {curX, outDockBgY, searchW, outDockBgH};
    s.baseX = s.rect.x;
    outSlots.push_back(s);
    curX += searchW + rowSpacing;
  }

  // 5. DockApps items
  outAppsStartX = curX;
  outAppsW = appsListW;
  double itemSpacing = 2.0 * scale;
  for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
    const auto &e = entries[i];
    bool isSep = (e.appId == "SEPARATOR");
    if (isSep && !hasPinned)
      continue;

    double w =
        isSep ? (9.0 * scale) : (tileSize + (squircle ? 2.0 : 4.0) * scale);
    double shift = 0.0;
    if (!isSep) {
      auto it = animStates_.find(e.appId);
      if (it != animStates_.end())
        shift = it->second.shiftX.value();
    } else {
      shift = getVisualShiftForIndex(i);
    }

    LayoutSlot s;
    s.kind = LayoutSlot::Kind::AppEntry;
    s.dockEntryIndex = i;
    s.entry = e;
    s.baseX = curX;
    s.rect = {curX + shift, outDockBgY, w, outDockBgH};
    outSlots.push_back(std::move(s));
    curX += w + itemSpacing;
  }
}

void DockWindow::updateInputRegionAndExclusiveZone() {
  if (!dockSurface_.isCreated())
    return;
  const auto &cfg = cfg_.config();
  const auto &theme = cfg_.theme();

  bool changed = false;
  int ez =
      pinned_ ? static_cast<int>(std::round(cfg.height + theme.hyprlandGapsOut))
              : 0;
  if (ez != lastExclusiveZone_) {
    lastExclusiveZone_ = ez;
    dockSurface_.setExclusiveZone(ez);
    changed = true;
  }

  std::vector<LayoutSlot> slots;
  double bgX, bgW, bgY, bgH, appsX, appsW;
  computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);

  int surfW = dockSurface_.width();
  int surfH = dockSurface_.height();
  int rx = static_cast<int>(std::floor(bgX - kDockElevation));
  int ry = static_cast<int>(std::floor(bgY - kDockElevation));
  int rw = static_cast<int>(std::ceil(bgW + kDockElevation * 2.0));
  int rh = static_cast<int>(
      std::ceil(bgH + kDockElevation + theme.hyprlandGapsOut + 2.0));

  rx = std::clamp(rx, 0, surfW);
  ry = std::clamp(ry, 0, surfH);
  rw = std::clamp(rw, 0, surfW - rx);
  rh = std::clamp(rh, 0, surfH - ry);

  if (dockSurface_.setInputRect(rx, ry, rw, rh)) {
    changed = true;
  }
  if (changed) {
    dockSurface_.commitState();
  }
}

void DockWindow::tick(uint64_t nowMs) {
  if (startupStaggerActive_ && (nowMs - startupMs_) >= 1200) {
    startupStaggerActive_ = false;
    malloc_trim(0);
  }

  // Delayed DnD hover window activation (300ms)
  if (dndActivateDueMs_ > 0 && nowMs >= dndActivateDueMs_) {
    dndActivateDueMs_ = 0;
    if (!externalFolderDragActive_) {
      const auto &entries = taskbar_.dockEntries();
      if (dndActivateSlotIdx_ >= 0 &&
          dndActivateSlotIdx_ < static_cast<int>(entries.size())) {
        const auto &e = entries[dndActivateSlotIdx_];
        if (TaskbarApps::isFolder(e.appId)) {
          std::vector<LayoutSlot> slots;
          double bgX, bgW, bgY, bgH, appsX, appsW;
          computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);
          for (const auto &s : slots) {
            if (s.kind == LayoutSlot::Kind::AppEntry &&
                s.dockEntryIndex == dndActivateSlotIdx_) {
              double anchorY = popupAnchorYFromBottom(true);
              folderPopup_.openForFolder(wlOutput(), slotScreenCenterX(s),
                                         anchorY, e.appId, nowMs);
              break;
            }
          }
        } else if (!e.toplevels.empty()) {
          wl_.activateToplevel(e.toplevels[0]->id);
        }
      }
    }
  }

  previewPopup_.tick(nowMs);
  contextMenu_.tick(nowMs);
  folderPopup_.tick(nowMs);

  double targetBottomOffset = 0.0;
  computeRevealTarget(targetBottomOffset);

  bool anim = false;
  bool layoutAnim = false;
  if (!isResizingDock_) {
    if (std::abs(bottomMarginAnim_.target() - targetBottomOffset) > 0.2) {
      bottomMarginAnim_.animateTo(targetBottomOffset, 400.0,
                                  EasingType::OutCubic, nowMs);
      anim = true;
      layoutAnim = true;
    }
    if (bottomMarginAnim_.update(nowMs)) {
      anim = true;
      layoutAnim = true;
    }
  } else {
    if (std::abs(bottomMarginAnim_.value() - targetBottomOffset) > 0.01) {
      bottomMarginAnim_.setImmediate(targetBottomOffset);
      layoutAnim = true;
    }
  }

  if (effectiveHeightAnim_.update(nowMs)) {
    anim = true;
    layoutAnim = true;
  }
  if (searchWidthAnim_.update(nowMs)) {
    anim = true;
    layoutAnim = true;
  }
  if (appsExtraWidthAnim_.update(nowMs)) {
    anim = true;
    layoutAnim = true;
  }
  anim |= pinHeightAnim_.update(nowMs);
  anim |= folderPlaceholderX_.update(nowMs);
  anim |= folderPlaceholderOpacity_.update(nowMs);
  anim |= tooltipProgress_.update(nowMs);

  // Update drag snap / poof animations
  if (dragSnapActive_) {
    bool sx = dragSnapX_.update(nowMs);
    bool sy = dragSnapY_.update(nowMs);
    dragOverlayX_ = dragSnapX_.value();
    dragOverlayY_ = dragSnapY_.value();
    if (!sx && !sy) {
      bool commit = snapCommitPending_;
      dragSnapActive_ = false;
      dragFloatingActive_ = false;
      snapCommitPending_ = false;
      if (commit && dragSourceIndex_ != -1 && dragTargetIndex_ != -1 &&
          dragSourceIndex_ != dragTargetIndex_) {
        taskbar_.reorderDockEntry(dragSourceIndex_, dragTargetIndex_, nowMs);
        taskbar_.rebuild(wl_.toplevels(), nowMs);
      }
      draggingAppId_.clear();
      dragSourceIndex_ = -1;
      dragTargetIndex_ = -1;
      dragOutsideDock_ = false;
      appsExtraWidthAnim_.setImmediate(0.0);
      for (auto &kv : animStates_) {
        kv.second.shiftX.setImmediate(0.0);
      }
      onModelUpdated(nowMs);
      updateDragOverlaySurface();
    } else {
      updateDragOverlaySurface();
    }
  }
  if (dragPoofActive_) {
    bool ps = poofScale_.update(nowMs);
    bool po = poofOpacity_.update(nowMs);
    if (!ps && !po) {
      dragPoofActive_ = false;
      dragOutsideDock_ = false;
      dragFloatingActive_ = false;
      updateDragOverlaySurface();
    } else {
      updateDragOverlaySurface(true);
    }
  }

  const auto &entries = taskbar_.dockEntries();
  for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
    const auto &e = entries[i];
    if (e.appId == "SEPARATOR")
      continue;
    auto &st = animForKey(e.appId, i, nowMs);
    anim |= st.entranceY.update(nowMs);
    anim |= st.entranceOpacity.update(nowMs);
    anim |= st.entranceScale.update(nowMs);
    anim |= st.shiftX.update(nowMs);
    anim |= st.iconY.update(nowMs);
    anim |= st.iconScale.update(nowMs);
    anim |= st.progressWidth.update(nowMs);
    anim |= st.rippleRadius.update(nowMs);
    anim |= st.rippleOpacity.update(nowMs);

    for (int di = 0; di < 3; ++di) {
      anim |= st.dotWidth[di].update(nowMs);
      anim |= st.dotActive[di].update(nowMs);
    }
    anim |= st.squircleDotSize.update(nowMs);
    anim |= st.squircleDotActive.update(nowMs);
    anim |= st.folderBarWidth.update(nowMs);

    // Multi-stage pop / jelly sequences
    if (st.popPhase == 1 && !st.iconY.running() && !st.iconScale.running()) {
      bool running =
          !e.toplevels.empty() || (folderPopup_.activeAppId() == e.appId);
      if (running) {
        st.iconY.animateTo(0.0, 110.0, EasingType::OutQuad, nowMs);
        st.popPhase = 0;
      } else {
        st.iconScale.animateTo(0.94, 60.0, EasingType::InOutQuad, nowMs);
        st.popPhase = 2;
      }
      anim = true;
    } else if (st.popPhase == 2 && !st.iconScale.running()) {
      st.iconScale.animateTo(1.0, 55.0, EasingType::OutQuad, nowMs);
      st.popPhase = 0;
      anim = true;
    }
  }

  // Apps button entrance/pop
  {
    auto &st = animForKey("__apps__", -10, nowMs);
    anim |= st.entranceY.update(nowMs);
    anim |= st.entranceOpacity.update(nowMs);
    anim |= st.entranceScale.update(nowMs);
    anim |= st.iconY.update(nowMs);
    anim |= st.iconScale.update(nowMs);
    anim |= st.rippleRadius.update(nowMs);
    anim |= st.rippleOpacity.update(nowMs);
    if (st.popPhase == 1 && !st.iconScale.running()) {
      st.iconScale.animateTo(0.94, 60.0, EasingType::InOutQuad, nowMs);
      st.popPhase = 2;
      anim = true;
    } else if (st.popPhase == 2 && !st.iconScale.running()) {
      st.iconScale.animateTo(1.0, 55.0, EasingType::OutQuad, nowMs);
      st.popPhase = 0;
      anim = true;
    }
  }

  bool revealed = isRevealedOnScreen();

  if (!isResizingDock_ && !effectiveHeightAnim_.running() &&
      !appsExtraWidthAnim_.running()) {
    syncSurfaceSize();
  }

  if (layoutAnim) {
    updateInputRegionAndExclusiveZone();
  }
  if (anim || (hasIndeterminateProgress_ && revealed)) {
    dockSurface_.requestFrame();
  }
}

uint64_t DockWindow::nextWakeupMs(uint64_t nowMs) const {
  uint64_t waitMs = previewPopup_.nextWakeupMs(nowMs);
  waitMs = std::min(waitMs, contextMenu_.nextWakeupMs(nowMs));
  waitMs = std::min(waitMs, folderPopup_.nextWakeupMs(nowMs));

  if (bottomMarginAnim_.running() || effectiveHeightAnim_.running() ||
      searchWidthAnim_.running() || appsExtraWidthAnim_.running() ||
      pinHeightAnim_.running() || folderPlaceholderX_.running() ||
      folderPlaceholderOpacity_.running() || tooltipProgress_.running() ||
      dragSnapActive_ || dragPoofActive_) {
    return 16;
  }

  bool revealed = isRevealedOnScreen();
  if (hasIndeterminateProgress_ && revealed) {
    return 16;
  }

  for (const auto &kv : animStates_) {
    const auto &st = kv.second;
    if (st.entranceY.running() || st.entranceOpacity.running() ||
        st.entranceScale.running() || st.shiftX.running() ||
        st.iconY.running() || st.iconScale.running() ||
        st.progressWidth.running() || st.rippleRadius.running() ||
        st.rippleOpacity.running() || st.popPhase != 0 ||
        st.dotWidth[0].running() || st.dotWidth[1].running() ||
        st.dotWidth[2].running() || st.dotActive[0].running() ||
        st.dotActive[1].running() || st.dotActive[2].running() ||
        st.squircleDotSize.running() || st.squircleDotActive.running() ||
        st.folderBarWidth.running()) {
      return 16;
    }
  }

  if (dndActivateDueMs_ > 0) {
    uint64_t rem =
        (nowMs < dndActivateDueMs_) ? (dndActivateDueMs_ - nowMs) : 0;
    waitMs = std::min(waitMs, rem);
  }
  if (startupStaggerActive_) {
    uint64_t endMs = startupMs_ + 1200;
    uint64_t rem = (nowMs < endMs) ? (endMs - nowMs) : 0;
    waitMs = std::min(waitMs, rem);
  }
  return waitMs;
}

void DockWindow::requestRedraw() { dockSurface_.requestFrame(); }

std::string
DockWindow::resolveIconForEntry(const TaskbarAppEntry &entry) const {
  if (TaskbarApps::isFolder(entry.appId)) {
    return taskbar_.folderIconName(TaskbarApps::folderPathForId(entry.appId));
  }
  return desktop_.guessIcon(entry.appId, [this](const std::string &n) {
    return icons_.iconExists(n);
  });
}

std::string DockWindow::tooltipForSlot(const LayoutSlot &slot) const {
  if (slot.kind == LayoutSlot::Kind::Apps)
    return "All applications";
  if (slot.kind == LayoutSlot::Kind::Search)
    return "Search";
  if (slot.kind == LayoutSlot::Kind::AppEntry) {
    if (TaskbarApps::isFolder(slot.entry.appId)) {
      std::string fp = TaskbarApps::folderPathForId(slot.entry.appId);
      return fp == "/" ? "/" : TaskbarApps::folderNameForPath(fp);
    }
    if (auto de = desktop_.heuristicLookup(slot.entry.appId)) {
      return de->name;
    }
    return DesktopEntries::toTitleCase(slot.entry.appId);
  }
  return "";
}

void DockWindow::renderDock(cairo_t *cr, int /*w*/, int /*h*/) {
  const auto &cfg = cfg_.config();
  const auto &theme = cfg_.theme();
  double scale = dockScale();
  bool squircle = cfg.squircleTiles;
  double tileSize = 42.0 * scale;
  double squircleRadius = tileSize * (10.0 / 42.0);
  double squircleIconSize = tileSize * (28.0 / 42.0);
  double normalIconSize = tileSize * (34.0 / 42.0);
  uint64_t now = WaylandApp::nowMs();

  std::vector<LayoutSlot> slots;
  double bgX = 0, bgW = 0, bgY = 0, bgH = 0, appsX = 0, appsW = 0;
  computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);

  // Dock shadow + background pill
  double bgRadius = theme.roundingLarge * scale;
  ldock::ui::drawSoftShadow(cr, bgX, bgY, bgW, bgH, bgRadius, theme.colors.colShadow, 7.0,
                 2.0);
  ldock::ui::drawRoundedRect(cr, bgX, bgY, bgW, bgH, bgRadius, theme.colors.colLayer0,
                  theme.colors.colLayer0Border, 1.0);

  // External folder drop placeholder
  if (folderPlaceholderOpacity_.value() > 0.01 &&
      externalFolderInsertIndex_ >= 0) {
    double phOp = folderPlaceholderOpacity_.value();
    double pw = (squircle ? 42.0 : 40.0) * scale;
    double ph = pw;
    double pr = squircle ? (14.0 * scale) : (theme.roundingSmall * scale);
    double sw = slotWidth();
    double px = appsX + folderPlaceholderX_.value() * sw + (sw - pw) * 0.5;
    double py = bgY + (bgH - ph) * 0.5;
    cairo_save(cr);
    double sc = phOp > 0.5 ? 1.0 : 0.8;
    cairo_translate(cr, px + pw * 0.5, py + ph * 0.5);
    cairo_scale(cr, sc, sc);
    cairo_translate(cr, -(px + pw * 0.5), -(py + ph * 0.5));
    ldock::ui::drawRoundedRect(
        cr, px, py, pw, ph, pr,
        Color::transparentize(theme.colors.colPrimary, 1.0 - 0.15 * phOp),
        Color::transparentize(theme.colors.colPrimary, 1.0 - 0.65 * phOp), 1.5);
    ldock::ui::drawMaterialSymbol(cr, "create_new_folder", 20.0 * scale,
                       theme.colors.colPrimary.withAlpha(phOp), px + pw * 0.5,
                       py + ph * 0.5);
    cairo_restore(cr);
  }

  for (const auto &s : slots) {
    if (s.kind == LayoutSlot::Kind::Pin) {
      auto &st = animForKey("__apps__", -10, now);
      double op = st.entranceOpacity.value();
      double ey = st.entranceY.value();
      double es = st.entranceScale.value();

      cairo_save(cr);
      double cx = s.rect.x + s.rect.w * 0.5;
      double by = s.rect.y + s.rect.h;
      cairo_translate(cr, cx, by + ey);
      cairo_scale(cr, es, es);
      cairo_translate(cr, -cx, -by);

      Color bg = pinned_ ? theme.colors.colPrimary
                         : (pinHovered_ ? theme.colors.colLayer1Hover
                                        : theme.colors.colLayer1);
      if (pinPressed_)
        bg = pinned_ ? theme.colors.colPrimaryActive
                     : theme.colors.colLayer1Active;
      bg = bg.withAlpha(bg.a * op);
      double r =
          (pinPressed_ ? theme.roundingSmall : theme.roundingNormal) * scale;
      ldock::ui::drawRoundedRect(cr, s.rect.x, s.rect.y, s.rect.w, s.rect.h, r, bg);
      Color fg = (pinned_ ? theme.m3.m3onPrimary : theme.colors.colOnLayer0)
                     .withAlpha(op);
      ldock::ui::drawMaterialSymbol(cr, "keep", theme.fontLarger * scale, fg,
                         s.rect.x + s.rect.w * 0.5, s.rect.y + s.rect.h * 0.5);
      cairo_restore(cr);
      continue;
    }

    if (s.kind == LayoutSlot::Kind::DockResizeSep) {
      bool active = sepHovered_ || isResizingDock_;
      double lw = active ? 2.0 : 1.0;
      Color lc =
          active ? theme.colors.colPrimary : theme.colors.colOutlineVariant;
      ldock::ui::drawRoundedRect(cr, s.rect.x + (s.rect.w - lw) * 0.5, s.rect.y, lw,
                      s.rect.h, lw * 0.5, lc);
      continue;
    }

    if (s.kind == LayoutSlot::Kind::Search) {
      auto &st = animForKey("__apps__", -10, now);
      double op = st.entranceOpacity.value();
      if (op <= 0.005)
        continue;
      double ey = st.entranceY.value();
      double es = st.entranceScale.value();

      cairo_save(cr);
      double cx = s.rect.x + s.rect.w * 0.5;
      double by = s.rect.y + s.rect.h;
      cairo_translate(cr, cx, by + ey);
      cairo_scale(cr, es, es);
      cairo_translate(cr, -cx, -by);

      bool useGroup = (op < 0.999);
      if (useGroup) {
        cairo_rectangle(cr, s.rect.x - 4.0, s.rect.y - 4.0, s.rect.w + 8.0,
                        s.rect.h + 8.0);
        cairo_clip(cr);
        cairo_push_group(cr);
      }
      if (cfg.searchStyle == "icon") {
        double bw = squircle ? tileSize : (48.0 * scale);
        double bx = s.rect.x + (s.rect.w - bw) * 0.5;
        double by2 = s.rect.y + (s.rect.h - bw) * 0.5;
        double br =
            squircle ? squircleRadius : (theme.roundingVerySmall * scale);
        if (squircle) {
          ldock::ui::drawRoundedRect(cr, bx, by2, bw, bw, br,
                          Color::transparentize(theme.colors.colOnLayer0, 0.90),
                          Color::transparentize(theme.colors.colOnLayer0, 0.89),
                          1.0);
          if (searchHovered_) {
            ldock::ui::drawRoundedRect(
                cr, bx, by2, bw, bw, br,
                Color::transparentize(theme.colors.colOnLayer0, 0.92));
          }
        } else if (searchHovered_) {
          ldock::ui::drawRoundedRect(
              cr, bx, by2, bw, bw, br,
              Color::transparentize(theme.colors.colOnLayer0, 0.92));
        }
        ldock::ui::drawMaterialSymbol(cr, "search", tileSize * (squircle ? 0.52 : 0.57),
                           theme.colors.colOnLayer0, bx + bw * 0.5,
                           by2 + bw * 0.5);
      } else if (cfg.searchStyle == "pill" || cfg.searchStyle == "input") {
        double ph = squircle ? tileSize : (36.0 * scale);
        double px = s.rect.x + 3.0 * scale;
        double pw = std::max(10.0, s.rect.w - 6.0 * scale);
        double py = s.rect.y + (s.rect.h - ph) * 0.5;
        double pr = squircle ? squircleRadius : ph * 0.5;
        if (searchPressed_) {
          double pcx = px + pw * 0.5, pcy = py + ph * 0.5;
          cairo_translate(cr, pcx, pcy);
          cairo_scale(cr, 0.96, 0.96);
          cairo_translate(cr, -pcx, -pcy);
        }
        Color bg = searchHovered_ ? theme.colors.colLayer1Hover
                                  : theme.colors.colLayer1;
        Color border =
            searchHovered_
                ? Color::transparentize(theme.colors.colPrimary, 0.55)
                : Color::transparentize(theme.colors.colLayer0Border, 0.15);
        ldock::ui::drawRoundedRect(cr, px, py, pw, ph, pr, bg, border, 1.0);
        ldock::ui::drawMaterialSymbol(cr, "search", 18.0 * scale, theme.colors.colOnLayer0,
                           px + 12.0 * scale + 9.0 * scale, py + ph * 0.5);
        drawText(cr, "Search", theme.fontMain, theme.fontSmall * scale,
                 theme.colors.colSubtext, px + 38.0 * scale, py,
                 std::max(10.0, pw - 50.0 * scale), ph, TextAlign::Left);
      }
      if (useGroup) {
        cairo_pop_group_to_source(cr);
        cairo_paint_with_alpha(cr, op);
      }
      cairo_restore(cr);
      continue;
    }

    // Apps button or DockAppEntry
    if (s.entry.appId == "SEPARATOR") {
      double sepMargin = 5.0 * scale + theme.roundingNormal * scale;
      double sy = s.rect.y + sepMargin;
      double sh = std::max(8.0, s.rect.h - sepMargin * 2.0);
      ldock::ui::drawRoundedRect(cr, s.rect.x + (s.rect.w - 1.0) * 0.5, sy, 1.0, sh, 0.5,
                      theme.colors.colOutlineVariant);
      continue;
    }

    bool isApps = (s.kind == LayoutSlot::Kind::Apps);
    bool isFolder = TaskbarApps::isFolder(s.entry.appId);
    bool isFolderOpen =
        isFolder && (folderPopup_.activeAppId() == s.entry.appId);
    bool isBeingDragged = (isDraggingApp_ || dragSnapActive_) &&
                          (s.dockEntryIndex == dragSourceIndex_);
    if (isBeingDragged)
      continue;

    std::string key = isApps ? "__apps__" : s.entry.appId;
    auto &st = animForKey(key, s.dockEntryIndex, now);

    bool isHovered =
        (!isDraggingApp_ && dragSourceIndex_ == -1 && hoveredKey_ == key);
    bool hasWindows = !s.entry.toplevels.empty();
    const ProgressInfo &pi = st.lastProgress;
    bool hasProg = !isApps && pi.active;

    double op = st.entranceOpacity.value();
    if (op <= 0.005)
      continue;
    double ey = st.entranceY.value();
    double es = st.entranceScale.value();

    cairo_save(cr);
    double bx = s.rect.x;
    double by = s.rect.y;
    double bw = s.rect.w;
    double bh = s.rect.h;
    cairo_translate(cr, bx + bw * 0.5, by + bh + ey);
    cairo_scale(cr, es, es);
    cairo_translate(cr, -(bx + bw * 0.5), -(by + bh));

    bool useGroup = (op < 0.999);
    if (useGroup) {
      cairo_rectangle(cr, bx - 8.0, by - 8.0, bw + 16.0, bh + 16.0);
      cairo_clip(cr);
      cairo_push_group(cr);
    }

    // Normal mode hover/open background & ripple
    double topBottomInset = squircle ? 0.0 : (4.0 * scale);
    double bgRectY = by + topBottomInset;
    double bgRectH = std::max(4.0, bh - topBottomInset * 2.0);
    double bgR = squircle ? squircleRadius : (theme.roundingVerySmall * scale);

    if (!squircle && (isHovered || isFolderOpen)) {
      ldock::ui::drawRoundedRect(cr, bx, bgRectY, bw, bgRectH, bgR,
                      Color::transparentize(theme.colors.colOnLayer0, 0.92));
    }
    if (!squircle && st.rippleOpacity.value() > 0.005) {
      cairo_save(cr);
      roundedRectPath(cr, bx, bgRectY, bw, bgRectH, bgR);
      cairo_clip(cr);
      Color rc = Color::transparentize(theme.colors.colOnLayer0, 0.88);
      ldock::ui::setColor(cr, rc, st.rippleOpacity.value());
      cairo_arc(cr, bx + st.rippleCenterX, by + st.rippleCenterY,
                st.rippleRadius.value(), 0, 6.28318530718);
      cairo_fill(cr);
      cairo_restore(cr);
    }

    // Tile container position
    double liftY = (squircle && (hasWindows || isFolderOpen || hasProg))
                       ? (2.0 * scale)
                       : 0.0;
    double tileW = squircle ? tileSize : normalIconSize;
    double tileH = tileW;
    double tileCX = bx + bw * 0.5;
    double tileCY = by + bh * 0.5 + st.iconY.value() - liftY;
    double tileX = tileCX - tileW * 0.5;
    double tileY = tileCY - tileH * 0.5;

    cairo_save(cr);
    cairo_translate(cr, tileCX, tileCY);
    cairo_scale(cr, st.iconScale.value(), st.iconScale.value());
    cairo_translate(cr, -tileCX, -tileCY);

    std::string iconName = isApps ? "" : resolveIconForEntry(s.entry);

    if (squircle) {
      cairo_save(cr);
      roundedRectPath(cr, tileX, tileY, tileW, tileH, squircleRadius);
      cairo_clip(cr);

      // Ambient blurred icon backdrop
      if (isApps) {
        ldock::ui::drawRoundedRect(cr, tileX, tileY, tileW, tileH, 0.0,
                        theme.colors.colPrimary.withAlpha(0.28));
      } else if (auto *bd = icons_.getSquircleBackdropSurface(
                     iconName, static_cast<int>(std::round(tileW)))) {
        drawSurfaceScaled(cr, bd, tileX, tileY, tileW, tileH);
      }

      // 10% translucent base
      ldock::ui::drawRoundedRect(cr, tileX, tileY, tileW, tileH, 0.0,
                      Color::transparentize(theme.colors.colOnLayer0, 0.90));

      if (isHovered) {
        ldock::ui::drawRoundedRect(cr, tileX, tileY, tileW, tileH, 0.0,
                        Color::transparentize(theme.colors.colOnLayer0, 0.92));
      }

      // Squircle ripple
      if (st.rippleOpacity.value() > 0.005) {
        Color rc = Color::transparentize(theme.colors.colOnLayer0, 0.88);
        ldock::ui::setColor(cr, rc, st.rippleOpacity.value());
        cairo_arc(cr, tileX + (st.rippleCenterX - (bw - tileW) * 0.5),
                  tileY + (st.rippleCenterY - (bh - tileH) * 0.5),
                  st.rippleRadius.value(), 0, 6.28318530718);
        cairo_fill(cr);
      }
      cairo_restore(cr);

      // Squircle border
      Color brCol = isFolderOpen
                        ? theme.colors.colPrimary
                        : Color::transparentize(theme.colors.colOnLayer0, 0.89);
      ldock::ui::drawRoundedRect(cr, tileX, tileY, tileW, tileH, squircleRadius,
                      Color{0, 0, 0, 0}, brCol, isFolderOpen ? 1.5 : 1.0);
    }

    // Foreground icon
    double fgSize = squircle ? squircleIconSize : normalIconSize;
    double fgX = tileCX - fgSize * 0.5;
    double fgY = tileCY - fgSize * 0.5;
    if (isApps) {
      ldock::ui::drawMaterialSymbol(cr, "apps", tileSize * (squircle ? 0.57 : 0.52),
                         theme.colors.colOnLayer0, tileCX, tileCY);
    } else {
      int reqPx = std::max(16, static_cast<int>(std::round(fgSize)));
      cairo_surface_t *iconSurf =
          (!squircle && cfg.monochromeIcons)
              ? icons_.getMonochromeSurface(iconName, reqPx,
                                            theme.colors.colPrimary)
              : icons_.getIconSurface(iconName, reqPx);
      if (iconSurf) {
        drawSurfaceScaled(cr, iconSurf, fgX, fgY, fgSize, fgSize);
      }
    }
    cairo_restore(cr); // tile scale

    // Animated bottom indicators (progress / macOS dot / Windows 11 dashes)
    bool anyDotAnimating =
        !isApps &&
        (st.dotWidth[0].value() > 0.2 || st.dotWidth[1].value() > 0.2 ||
         st.dotWidth[2].value() > 0.2 || st.folderBarWidth.value() > 0.2);
    if (hasProg || hasWindows || isFolderOpen || anyDotAnimating) {
      double indBottomMargin = (squircle ? 2.0 : 6.5) * scale;
      double indCY =
          by + bh - indBottomMargin - ((squircle ? 5.0 : 3.0) * scale) * 0.5;
      if (hasProg) {
        double tw = 32.0 * scale;
        double th = 3.5 * scale;
        double tx = tileCX - tw * 0.5;
        double ty = indCY - th * 0.5;
        cairo_save(cr);
        roundedRectPath(cr, tx, ty, tw, th, th * 0.5);
        ldock::ui::setColor(cr, theme.colors.colLayer2);
        cairo_fill_preserve(cr);
        cairo_clip(cr);

        if (!pi.indeterminate && pi.progress >= 0.0) {
          double fw =
              std::max(th, tw * std::clamp(st.progressWidth.value(), 0.0, 1.0));
          ldock::ui::drawRoundedRect(cr, tx, ty, fw, th, th * 0.5,
                          theme.colors.colPrimary);
        } else {
          double rw = 10.0 * scale;
          double phase = static_cast<double>(now % 900) / 900.0;
          double k = evalEasing(EasingType::InOutSine, phase);
          double rx = tx - rw + (tw + rw) * k;
          ldock::ui::drawRoundedRect(cr, rx, ty, rw, th, th * 0.5,
                          theme.colors.colPrimary);
        }
        cairo_restore(cr);
      } else if (squircle) {
        if (hasWindows || isFolderOpen) {
          double ds = st.squircleDotSize.value() * scale;
          Color dc =
              Color::mix(theme.colors.colPrimary,
                         Color::transparentize(theme.colors.colOnLayer0, 0.35),
                         st.squircleDotActive.value());
          ldock::ui::drawRoundedRect(cr, tileCX - ds * 0.5, indCY - ds * 0.5, ds, ds,
                          ds * 0.5, dc);
        }
      } else {
        if (isFolder) {
          double fw = st.folderBarWidth.value() * scale;
          if (fw > 0.2) {
            double fh = 3.0 * scale;
            ldock::ui::drawRoundedRect(cr, tileCX - fw * 0.5, indCY - fh * 0.5, fw, fh,
                            fh * 0.5, theme.colors.colPrimary);
          }
        } else {
          double sp = 3.0 * scale;
          double dh = 3.0 * scale;
          int visIdx[3];
          int visCount = 0;
          for (int di = 0; di < 3; ++di) {
            if (st.dotWidth[di].value() > 0.2)
              visIdx[visCount++] = di;
          }
          if (visCount > 0) {
            double totalW = 0.0;
            double ws[3]{};
            double gaps[2]{};
            for (int k = 0; k < visCount; ++k) {
              int di = visIdx[k];
              double w = st.dotWidth[di].value() * scale;
              ws[k] = w;
              totalW += w;
              if (k + 1 < visCount) {
                int nextDi = visIdx[k + 1];
                double gapFactor =
                    std::clamp(std::min(st.dotWidth[di].value(),
                                        st.dotWidth[nextDi].value()) /
                                   6.0,
                               0.0, 1.0);
                double g = sp * gapFactor;
                gaps[k] = g;
                totalW += g;
              }
            }
            double dx = tileCX - totalW * 0.5;
            Color inactiveCol =
                Color::transparentize(theme.colors.colOnLayer0, 0.45);
            for (int k = 0; k < visCount; ++k) {
              int di = visIdx[k];
              double alphaScale =
                  std::clamp(st.dotWidth[di].value() / 6.0, 0.0, 1.0);
              Color dc = Color::mix(theme.colors.colPrimary, inactiveCol,
                                    st.dotActive[di].value());
              dc.a *= alphaScale;
              double w = ws[k];
              double r = std::min(dh * 0.5, w * 0.5);
              ldock::ui::drawRoundedRect(cr, dx, indCY - dh * 0.5, w, dh, r, dc);
              if (k + 1 < visCount)
                dx += w + gaps[k];
            }
          }
        }
      }
    }

    if (useGroup) {
      cairo_pop_group_to_source(cr);
      cairo_paint_with_alpha(cr, op);
    }
    cairo_restore(cr);
  }

  // Animated StyledToolTipContent positioned cleanly 8px above visible dock
  // panel top
  double tipProg = std::clamp(tooltipProgress_.value(), 0.0, 1.0);
  if (tipProg > 0.005 && !tooltipText_.empty()) {
    Vec2 ext = measureTextNoCr(tooltipText_, theme.fontMain, theme.fontSmaller);
    double targetW = std::ceil(ext.x) + 20.0;  // horizontalPadding = 10
    double targetH = std::round(ext.y) + 10.0; // verticalPadding = 5
    double surfW = dockSurface_.width() > 0 ? dockSurface_.width() : 1920.0;
    double fullLeft = std::clamp(tooltipCenterX_ - targetW * 0.5, 6.0,
                                 std::max(6.0, surfW - targetW - 6.0));
    double cx = fullLeft + targetW * 0.5;

    double curW = targetW * tipProg;
    double curH = targetH * tipProg;
    if (curW > 1.0 && curH > 1.0) {
      double px = cx - curW * 0.5;
      double py = (bgY - 8.0) - curH;
      double r = std::min(theme.roundingVerySmall, std::min(curW, curH) * 0.5);

      bool useTipGroup = (tipProg < 0.999);
      if (useTipGroup) {
        cairo_save(cr);
        cairo_rectangle(cr, px - 2.0, py - 2.0, curW + 4.0, curH + 4.0);
        cairo_clip(cr);
        cairo_push_group(cr);
      }
      ldock::ui::drawRoundedRect(cr, px, py, curW, curH, r, theme.colors.colTooltip);
      cairo_save(cr);
      roundedRectPath(cr, px, py, curW, curH, r);
      cairo_clip(cr);
      drawText(cr, tooltipText_, theme.fontMain, theme.fontSmaller,
               theme.colors.colOnTooltip, cx - targetW * 0.5,
               py + (curH - targetH) * 0.5, targetW, targetH,
               TextAlign::Center);
      cairo_restore(cr);
      if (useTipGroup) {
        cairo_pop_group_to_source(cr);
        cairo_paint_with_alpha(cr, tipProg);
        cairo_restore(cr);
      }
    }
  }
}

void DockWindow::updateDragOverlaySurface(bool forceRedraw) {
  bool need = dragFloatingActive_ || dragPoofActive_;
  int left =
      static_cast<int>(std::round(dragOverlayX_ - kDragOverlaySize * 0.5));
  int top =
      static_cast<int>(std::round(dragOverlayY_ - kDragOverlaySize * 0.5));

  if (need && !dragOverlaySurface_.isCreated()) {
    uint32_t anchor =
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    lastDragOverlayLeft_ = left;
    lastDragOverlayTop_ = top;
    lastDragRenderCanRemove_ = dragOutsideCanRemove_;
    dragOverlaySurface_.create(wlOutput(), ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
                               anchor, kDragOverlaySize, kDragOverlaySize,
                               "logical-dock:drag-overlay", 0);
    dragOverlaySurface_.setExclusiveZone(-1);
    dragOverlaySurface_.setMargins(top, 0, 0, left);
    dragOverlaySurface_.setEmptyInputRegion();
    dragOverlaySurface_.commitState();
  } else if (!need && dragOverlaySurface_.isCreated()) {
    dragOverlaySurface_.destroy();
    lastDragOverlayLeft_ = INT_MIN;
    lastDragOverlayTop_ = INT_MIN;
    malloc_trim(0);
  } else if (need && dragOverlaySurface_.isCreated()) {
    bool posChanged =
        (left != lastDragOverlayLeft_ || top != lastDragOverlayTop_);
    if (posChanged) {
      lastDragOverlayLeft_ = left;
      lastDragOverlayTop_ = top;
      dragOverlaySurface_.setMargins(top, 0, 0, left);
    }
    bool contentChanged = forceRedraw || dragPoofActive_ ||
                          (dragOutsideCanRemove_ != lastDragRenderCanRemove_);
    if (contentChanged) {
      lastDragRenderCanRemove_ = dragOutsideCanRemove_;
      dragOverlaySurface_.requestFrame();
    } else if (posChanged) {
      dragOverlaySurface_.commitState();
    }
  }
}

void DockWindow::renderDragOverlay(cairo_t *cr, int w, int h) {
  if (!dragFloatingActive_ && !dragPoofActive_)
    return;

  const auto &cfg = cfg_.config();
  const auto &theme = cfg_.theme();
  bool squircle = cfg.squircleTiles;
  double baseTileSize = std::round(cfg.height * 0.75);
  double squircleRadius = std::round(baseTileSize * 0.24);
  double iconSize = squircle ? std::round(baseTileSize * 0.67)
                             : std::round(baseTileSize * 0.81);
  double tileSize = squircle ? baseTileSize : iconSize;

  double sc = dragPoofActive_ ? poofScale_.value() : 1.0;
  double op = dragPoofActive_ ? poofOpacity_.value() : 1.0;
  if (op <= 0.005)
    return;

  double cx = w * 0.5;
  double cy = h * 0.5;
  double x = cx - tileSize * 0.5;
  double y = cy - tileSize * 0.5;

  cairo_save(cr);
  cairo_translate(cr, cx, cy);
  cairo_scale(cr, sc, sc);
  cairo_translate(cr, -cx, -cy);

  bool useGroup = (op < 0.999);
  if (useGroup) {
    cairo_rectangle(cr, x - 16.0, y - 16.0, tileSize + 32.0, tileSize + 32.0);
    cairo_clip(cr);
    cairo_push_group(cr);
  }

  if (squircle) {
    cairo_save(cr);
    roundedRectPath(cr, x, y, tileSize, tileSize, squircleRadius);
    cairo_clip(cr);
    if (dragOutsideIsApps_) {
      ldock::ui::drawRoundedRect(cr, x, y, tileSize, tileSize, 0.0,
                      theme.colors.colPrimary.withAlpha(0.28));
    } else if (!dragOutsideIconName_.empty()) {
      if (auto *bd = icons_.getSquircleBackdropSurface(
              dragOutsideIconName_, static_cast<int>(tileSize))) {
        drawSurfaceScaled(cr, bd, x, y, tileSize, tileSize);
      }
    }
    ldock::ui::drawRoundedRect(cr, x, y, tileSize, tileSize, 0.0,
                    Color::transparentize(theme.colors.colOnLayer0, 0.90));
    cairo_restore(cr);
    ldock::ui::drawRoundedRect(cr, x, y, tileSize, tileSize, squircleRadius,
                    Color{0, 0, 0, 0},
                    Color::transparentize(theme.colors.colOnLayer0, 0.89), 1.0);
  }

  double ix = cx - iconSize * 0.5;
  double iy = cy - iconSize * 0.5;
  if (dragOutsideIsApps_) {
    ldock::ui::drawMaterialSymbol(cr, "apps", squircle ? 24.0 : 22.0,
                       theme.colors.colOnLayer0, cx, cy);
  } else if (!dragOutsideIconName_.empty()) {
    int px = static_cast<int>(iconSize);
    cairo_surface_t *surf =
        (!squircle && cfg.monochromeIcons)
            ? icons_.getMonochromeSurface(dragOutsideIconName_, px,
                                          theme.colors.colPrimary)
            : icons_.getIconSurface(dragOutsideIconName_, px);
    if (surf)
      drawSurfaceScaled(cr, surf, ix, iy, iconSize, iconSize);
  }

  if (dragOutsideCanRemove_ && !dragPoofActive_) {
    double bx = x + tileSize - 13.0;
    double by = y + tileSize - 13.0;
    ldock::ui::drawRoundedRect(cr, bx, by, 18.0, 18.0, 9.0, theme.m3.m3error,
                    theme.colors.colLayer0, 1.5);
    ldock::ui::drawMaterialSymbol(cr, "delete", 12.0, theme.m3.m3onError, bx + 9.0,
                       by + 9.0);
  }

  if (useGroup) {
    cairo_pop_group_to_source(cr);
    cairo_paint_with_alpha(cr, op);
  }
  cairo_restore(cr);
}

void DockWindow::handlePointerEnter(double x, double y) {
  dockHovered_ = true;
  handlePointerMotion(x, y);
  dockSurface_.requestFrame();
}

void DockWindow::handlePointerLeave() {
  dockHovered_ = false;
  pinHovered_ = false;
  sepHovered_ = false;
  searchHovered_ = false;
  hoveredKey_.clear();
  hoveredDockIndex_ = -999;
  wl_.setCursor(CursorKind::Default);
  uint64_t now = WaylandApp::nowMs();
  updateTooltipState(now);
  if (!isDraggingApp_ && !isResizingDock_ && !previewPopup_.containsPointer()) {
    previewPopup_.scheduleHide(now);
  }
  dockSurface_.requestFrame();
}

void DockWindow::handlePointerMotion(double x, double y) {
  pointerX_ = x;
  pointerY_ = y;
  uint64_t now = WaylandApp::nowMs();

  // Active vertical dock resize
  if (isResizingDock_) {
    double distFromBottom = dockSurface_.height() - y;
    double delta = distFromBottom - resizeStartDistFromBottom_;
    dragDockHeight_ = std::clamp(resizeStartDockHeight_ + delta, 42.0, 96.0);
    updateTooltipState(now);
    updateInputRegionAndExclusiveZone();
    dockSurface_.requestFrame();
    return;
  }

  std::vector<LayoutSlot> slots;
  double bgX, bgW, bgY, bgH, appsX, appsW;
  computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);

  // Active drag reordering
  if (pointerDown_ && pressedButton_ == BTN_LEFT &&
      pressedKey_.rfind("app:", 0) == 0) {
    double dx = x - pressStartX_;
    double dy = y - pressStartY_;
    if (!isDraggingApp_ && std::hypot(dx, dy) > 6.0) {
      for (const auto &s : slots) {
        if (s.kind == LayoutSlot::Kind::AppEntry &&
            ("app:" + s.entry.appId) == pressedKey_ && s.dockEntryIndex >= 0) {
          isDraggingApp_ = true;
          dragSnapActive_ = false;
          dragPoofActive_ = false;
          snapCommitPending_ = false;
          dragOutsideDock_ = false;
          draggingAppId_ = s.entry.appId;
          dragSourceIndex_ = s.dockEntryIndex;
          dragTargetIndex_ = s.dockEntryIndex;
          dragStartIconCenterX_ = s.baseX + s.rect.w * 0.5;
          dragStartIconCenterY_ = bgY + bgH * 0.5;
          dragVisualDx_ = dx;
          dragVisualDy_ = dy;
          cachedSurfBottomOffset_ =
              hypr_.layerBottomOffset(outputName_, "logical-dock");
          previewPopup_.hideImmediate();
          updateTooltipState(now);
          auto &st = animForKey(s.entry.appId, s.dockEntryIndex, now);
          fadeRipple(st, now);
          st.iconY.setImmediate(0.0);
          st.iconScale.setImmediate(1.0);
          wl_.setCursor(CursorKind::Grabbing);
          break;
        }
      }
    }

    if (isDraggingApp_) {
      dragVisualDx_ = dx;
      dragVisualDy_ = dy;

      double listLocalX = x - appsX;
      double listLocalY = y - bgY;
      bool outside = (listLocalY < -26.0 || listLocalY > bgH + 26.0 ||
                      listLocalX < -38.0 || listLocalX > appsW + 38.0);
      bool prevOutside = dragOutsideDock_;
      dragOutsideDock_ = outside;

      // Compute overlay coordinates relative to full screen using drag-start
      // icon origin
      int scrW = (output_ && output_->width > 0) ? output_->width
                                                 : dockSurface_.width();
      int scrH = (output_ && output_->height > 0) ? output_->height : 1080;
      double dockOriginScreenX = (scrW - dockSurface_.width()) * 0.5;
      double dockOriginScreenY =
          scrH - cachedSurfBottomOffset_ - dockSurface_.height();

      dragOverlayX_ = dockOriginScreenX + dragStartIconCenterX_ + dx;
      dragOverlayY_ = dockOriginScreenY + dragStartIconCenterY_ + dy;
      dragOutsideIsApps_ = false;
      dragOutsideCanRemove_ = outside && taskbar_.isPinned(draggingAppId_);
      if (dragOutsideIconName_.empty()) {
        TaskbarAppEntry tmp;
        tmp.appId = draggingAppId_;
        dragOutsideIconName_ = resolveIconForEntry(tmp);
      }
      dragFloatingActive_ = true;
      updateDragOverlaySurface();

      int prevTarget = dragTargetIndex_;
      if (!outside) {
        double sw = slotWidth();
        int currentDelta = dragTargetIndex_ - dragSourceIndex_;
        double rawDelta = dx / sw;
        int newDelta = currentDelta;
        if (rawDelta > currentDelta + 0.58) {
          newDelta = static_cast<int>(std::floor(rawDelta + 0.42));
        } else if (rawDelta < currentDelta - 0.58) {
          newDelta = static_cast<int>(std::ceil(rawDelta - 0.42));
        }
        const auto &entries = taskbar_.dockEntries();
        int maxIdx = static_cast<int>(entries.size()) - 1;
        int candidate =
            std::clamp(dragSourceIndex_ + newDelta, 0, std::max(0, maxIdx));
        if (candidate >= 0 && candidate <= maxIdx &&
            entries[candidate].appId == "SEPARATOR") {
          if (newDelta > currentDelta && candidate + 1 <= maxIdx) {
            candidate += 1;
          } else if (newDelta < currentDelta && candidate - 1 >= 0) {
            candidate -= 1;
          } else {
            candidate = dragTargetIndex_;
          }
        }
        dragTargetIndex_ = candidate;
      }
      if (prevTarget != dragTargetIndex_ || prevOutside != dragOutsideDock_) {
        onModelUpdated(now);
      }
      dockSurface_.requestFrame();
      return;
    }
  }

  // Hit test slots
  bool nextPinHov = false, nextSepHov = false, nextSearchHov = false;
  std::string nextHovKey;
  int nextHovIdx = -999;
  const LayoutSlot *hovSlot = nullptr;

  for (const auto &s : slots) {
    if (!s.rect.contains(x, y))
      continue;
    if (s.kind == LayoutSlot::Kind::Pin) {
      nextPinHov = true;
      hovSlot = &s;
    } else if (s.kind == LayoutSlot::Kind::DockResizeSep) {
      nextSepHov = true;
      hovSlot = &s;
    } else if (s.kind == LayoutSlot::Kind::Search) {
      nextSearchHov = true;
      hovSlot = &s;
    } else if (s.kind == LayoutSlot::Kind::Apps) {
      nextHovKey = "__apps__";
      nextHovIdx = -10;
      hovSlot = &s;
    } else if (s.kind == LayoutSlot::Kind::AppEntry &&
               s.entry.appId != "SEPARATOR") {
      nextHovKey = s.entry.appId;
      nextHovIdx = s.dockEntryIndex;
      hovSlot = &s;
    }
    break;
  }

  if (nextSepHov)
    wl_.setCursor(CursorKind::SizeVer);
  else if (nextPinHov || nextSearchHov || !nextHovKey.empty())
    wl_.setCursor(CursorKind::Pointer);
  else
    wl_.setCursor(CursorKind::Default);

  bool changed = (nextPinHov != pinHovered_ || nextSepHov != sepHovered_ ||
                  nextSearchHov != searchHovered_ || nextHovKey != hoveredKey_);
  pinHovered_ = nextPinHov;
  sepHovered_ = nextSepHov;
  searchHovered_ = nextSearchHov;
  hoveredKey_ = nextHovKey;
  hoveredDockIndex_ = nextHovIdx;

  if (changed) {
    updateTooltipState(now);
  }

  if (hovSlot && hovSlot->kind == LayoutSlot::Kind::AppEntry &&
      !hovSlot->entry.toplevels.empty() && !dndHoveringDock_ &&
      !contextMenu_.isShowing() && !folderPopup_.isShowing() &&
      !externalFolderDragActive_) {
    double anchorY = popupAnchorYFromBottom(changed);
    previewPopup_.scheduleShow(wlOutput(), slotScreenCenterX(*hovSlot), anchorY,
                               hovSlot->entry, false, now);
  } else if (!previewPopup_.containsPointer()) {
    previewPopup_.scheduleHide(now);
  }

  if (changed)
    dockSurface_.requestFrame();
}

void DockWindow::handlePointerButton(uint32_t button, bool pressed, double x,
                                     double y) {
  handlePointerMotion(x, y);
  uint64_t now = WaylandApp::nowMs();

  std::vector<LayoutSlot> slots;
  double bgX, bgW, bgY, bgH, appsX, appsW;
  computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);

  const LayoutSlot *hit = nullptr;
  for (const auto &s : slots) {
    if (s.rect.contains(x, y)) {
      hit = &s;
      break;
    }
  }

  if (pressed) {
    pointerDown_ = true;
    pressedButton_ = button;
    pressStartX_ = x;
    pressStartY_ = y;
    pressedKey_.clear();

    if (hit && hit->kind == LayoutSlot::Kind::Pin && button == BTN_LEFT) {
      pinPressed_ = true;
      pressedKey_ = "__pin__";
      pinHeightAnim_.animateTo(55.0 * dockScale(), 200.0, EasingType::OutCubic,
                               now);
      dockSurface_.requestFrame();
      return;
    }
    if (hit && hit->kind == LayoutSlot::Kind::DockResizeSep &&
        button == BTN_LEFT) {
      isResizingDock_ = true;
      syncSurfaceSize();
      resizeStartDistFromBottom_ = dockSurface_.height() - y;
      resizeStartDockHeight_ = effectiveDockHeight();
      dragDockHeight_ = resizeStartDockHeight_;
      pressedKey_ = "__sep__";
      dockSurface_.requestFrame();
      return;
    }
    if (hit && hit->kind == LayoutSlot::Kind::Search) {
      searchPressed_ = (button == BTN_LEFT);
      pressedKey_ = "__search__";
      dockSurface_.requestFrame();
      return;
    }
    if (hit && (hit->kind == LayoutSlot::Kind::Apps ||
                (hit->kind == LayoutSlot::Kind::AppEntry &&
                 hit->entry.appId != "SEPARATOR"))) {
      bool isApps = (hit->kind == LayoutSlot::Kind::Apps);
      std::string key = isApps ? "__apps__" : hit->entry.appId;
      pressedKey_ = isApps ? "__apps__" : ("app:" + hit->entry.appId);
      auto &st = animForKey(key, hit->dockEntryIndex, now);
      triggerRipple(st, x - hit->rect.x, y - hit->rect.y, now);
      if (button == BTN_LEFT) {
        st.iconY.animateTo(0.0, 65.0, EasingType::OutQuad, now);
        st.iconScale.animateTo(0.82, 65.0, EasingType::OutQuad, now);
        st.popPhase = 0;
      }
      dockSurface_.requestFrame();
    }
    return;
  }

  // Release
  pointerDown_ = false;
  pinPressed_ = false;
  searchPressed_ = false;
  pinHeightAnim_.animateTo(35.0 * dockScale(), 200.0, EasingType::OutCubic,
                           now);

  if (isResizingDock_) {
    isResizingDock_ = false;
    double rounded = std::round(std::clamp(dragDockHeight_, 42.0, 96.0));
    dragDockHeight_ = rounded;
    effectiveHeightAnim_.setImmediate(rounded);
    cfg_.mutableConfig().height = rounded;
    cfg_.scheduleSave(now);
    updateTooltipState(now);
    syncSurfaceSize();
    updateInputRegionAndExclusiveZone();
    dockSurface_.requestFrame();
    return;
  }

  if (isDraggingApp_) {
    isDraggingApp_ = false;
    wl_.setCursor(CursorKind::Default);
    bool canRemove = taskbar_.isPinned(draggingAppId_);
    if (dragOutsideDock_ && canRemove) {
      std::string removeId = draggingAppId_;
      dragFloatingActive_ = false;
      dragPoofActive_ = true;
      poofScale_.animateFromTo(0.96, 0.25, 160.0, EasingType::InBack, now);
      poofOpacity_.animateFromTo(0.92, 0.0, 150.0, EasingType::InQuad, now);
      taskbar_.unpinApp(removeId, now);
      taskbar_.rebuild(wl_.toplevels(), now);
      draggingAppId_.clear();
      dragOutsideIconName_.clear();
      dragSourceIndex_ = -1;
      dragTargetIndex_ = -1;
      dragOutsideDock_ = false;
      appsExtraWidthAnim_.setImmediate(0.0);
      for (auto &kv : animStates_) {
        kv.second.shiftX.setImmediate(0.0);
      }
      onModelUpdated(now);
      updateDragOverlaySurface(true);
      return;
    }

    int from = dragSourceIndex_;
    int to =
        (!dragOutsideDock_ && dragTargetIndex_ >= 0) ? dragTargetIndex_ : from;
    const auto &entries = taskbar_.dockEntries();
    if (to < 0 || to >= static_cast<int>(entries.size()) ||
        entries[to].appId == "SEPARATOR") {
      to = from;
    }
    dragTargetIndex_ = to;
    snapCommitPending_ = (from != -1 && to != -1 && from != to);
    bool wasOutside = dragOutsideDock_;
    dragOutsideDock_ = false;
    dragOutsideCanRemove_ = false;
    syncAppsExtraWidth(now, 120.0, EasingType::OutCubic);
    dragFloatingActive_ = true;
    dragSnapActive_ = true;

    cachedSurfBottomOffset_ =
        hypr_.layerBottomOffset(outputName_, "logical-dock");
    int scrW =
        (output_ && output_->width > 0) ? output_->width : dockSurface_.width();
    int scrH = (output_ && output_->height > 0) ? output_->height : 1080;
    double dockOriginScreenX = (scrW - dockSurface_.width()) * 0.5;
    double dockOriginScreenY =
        scrH - cachedSurfBottomOffset_ - dockSurface_.height();

    std::vector<LayoutSlot> targetSlots;
    double tBgX = 0, tBgW = 0, tBgY = bgY, tBgH = bgH, tAppsX = 0, tAppsW = 0;
    computeSlots(targetSlots, tBgX, tBgW, tBgY, tBgH, tAppsX, tAppsW, true);
    double slotCenterX = dragStartIconCenterX_;
    for (const auto &s : targetSlots) {
      if (s.kind == LayoutSlot::Kind::AppEntry && s.dockEntryIndex == to) {
        slotCenterX = s.baseX + s.rect.w * 0.5;
        break;
      }
    }
    dragSnapX_.animateFromTo(dragOverlayX_, dockOriginScreenX + slotCenterX,
                             120.0, EasingType::OutCubic, now);
    dragSnapY_.animateFromTo(dragOverlayY_,
                             dockOriginScreenY + tBgY + tBgH * 0.5, 120.0,
                             EasingType::OutCubic, now);
    if (wasOutside) {
      onModelUpdated(now);
    }
    updateDragOverlaySurface();
    dockSurface_.requestFrame();
    return;
  }

  // Clear drag icon cache if drag never started
  dragOutsideIconName_.clear();

  // Fade ripple on any button
  for (auto &kv : animStates_) {
    if (kv.second.rippleOpacity.value() > 0.01) {
      fadeRipple(kv.second, now);
    }
  }

  if (!hit) {
    dockSurface_.requestFrame();
    return;
  }

  if (hit->kind == LayoutSlot::Kind::Pin && button == BTN_LEFT &&
      pressedKey_ == "__pin__") {
    pinned_ = !pinned_;
    updateInputRegionAndExclusiveZone();
    dockSurface_.requestFrame();
    return;
  }

  if (hit->kind == LayoutSlot::Kind::Search) {
    if (button == BTN_RIGHT) {
      openContextMenuForSlot(*hit, now);
    } else if (button == BTN_LEFT) {
      folderPopup_.close(now);
      DesktopEntries::execDetached(
          {"qs", "-c", "ii", "ipc", "call", "search", "toggle"});
    }
    dockSurface_.requestFrame();
    return;
  }

  if (hit->kind == LayoutSlot::Kind::Apps ||
      (hit->kind == LayoutSlot::Kind::AppEntry &&
       hit->entry.appId != "SEPARATOR")) {
    bool isApps = (hit->kind == LayoutSlot::Kind::Apps);
    std::string key = isApps ? "__apps__" : hit->entry.appId;
    auto &st = animForKey(key, hit->dockEntryIndex, now);

    if (button == BTN_RIGHT) {
      st.iconY.setImmediate(0.0);
      st.iconScale.setImmediate(1.0);
      openContextMenuForSlot(*hit, now);
      return;
    }
    if (button == BTN_MIDDLE) {
      bool running = !hit->entry.toplevels.empty();
      triggerButtonAnim(st, running, now);
      if (isApps) {
        DesktopEntries::execDetached(
            {"qs", "-c", "ii", "ipc", "call", "search", "appsToggle"});
      } else if (TaskbarApps::isFolder(hit->entry.appId)) {
        DesktopEntries::execDetached(
            {"xdg-open", TaskbarApps::folderPathForId(hit->entry.appId)});
      } else if (auto de = desktop_.heuristicLookup(hit->entry.appId)) {
        DesktopEntries::executeCommand(de->exec, de->path, de->icon, de->name,
                                       de->desktopPath);
      }
      return;
    }
    if (button == BTN_LEFT) {
      bool running = !hit->entry.toplevels.empty() ||
                     (folderPopup_.activeAppId() == hit->entry.appId);
      triggerButtonAnim(st, running, now);
      triggerAppClick(hit->entry, st, now);
    }
  }
}

void DockWindow::triggerAppClick(const TaskbarAppEntry &entry,
                                 ButtonAnimState &anim, uint64_t nowMs) {
  if (TaskbarApps::isFolder(entry.appId)) {
    std::vector<LayoutSlot> slots;
    double bgX, bgW, bgY, bgH, appsX, appsW;
    computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);
    for (const auto &s : slots) {
      if (s.kind == LayoutSlot::Kind::AppEntry &&
          s.entry.appId == entry.appId) {
        double anchorY = popupAnchorYFromBottom(true);
        folderPopup_.openForFolder(wlOutput(), slotScreenCenterX(s), anchorY,
                                   entry.appId, nowMs);
        break;
      }
    }
    return;
  }

  folderPopup_.close(nowMs);

  if (DesktopEntries::toLower(entry.appId) == "apps") {
    DesktopEntries::execDetached(
        {"qs", "-c", "ii", "ipc", "call", "search", "appsToggle"});
    return;
  }

  if (entry.toplevels.empty()) {
    if (auto de = desktop_.heuristicLookup(entry.appId)) {
      DesktopEntries::executeCommand(de->exec, de->path, de->icon, de->name,
                                     de->desktopPath);
    }
    return;
  }

  if (entry.toplevels.size() > 1) {
    if (!previewPopup_.isShowing() || previewPopup_.appId() != entry.appId) {
      std::vector<LayoutSlot> slots;
      double bgX, bgW, bgY, bgH, appsX, appsW;
      computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);
      for (const auto &s : slots) {
        if (s.kind == LayoutSlot::Kind::AppEntry &&
            s.entry.appId == entry.appId) {
          double anchorY = popupAnchorYFromBottom(true);
          previewPopup_.scheduleShow(wlOutput(), slotScreenCenterX(s), anchorY,
                                     entry, true, nowMs);
          break;
        }
      }
    } else {
      anim.lastFocused =
          (anim.lastFocused + 1) % static_cast<int>(entry.toplevels.size());
      wl_.activateToplevel(entry.toplevels[anim.lastFocused]->id);
    }
    return;
  }

  // Single window
  const auto &tl = entry.toplevels[0];
  if (tl->activated) {
    wl_.setToplevelMinimized(tl->id, true);
  } else {
    wl_.activateToplevel(tl->id);
  }
}

void DockWindow::triggerButtonAnim(ButtonAnimState &anim, bool isRunning,
                                   uint64_t nowMs) {
  if (isRunning) {
    anim.iconY.animateTo(-2.0, 90.0, EasingType::OutCubic, nowMs);
    anim.iconScale.animateTo(1.0, 90.0, EasingType::OutCubic, nowMs);
    anim.popPhase = 1;
  } else {
    anim.iconY.setImmediate(0.0);
    anim.iconScale.animateTo(1.0, 70.0, EasingType::OutCubic, nowMs);
    anim.popPhase = 1;
  }
}

void DockWindow::triggerRipple(ButtonAnimState &anim, double localX,
                               double localY, uint64_t nowMs) {
  anim.rippleCenterX = localX;
  anim.rippleCenterY = localY;
  anim.rippleRadius.animateFromTo(0.0, 46.0 * dockScale(), 260.0,
                                  EasingType::OutCubic, nowMs);
  anim.rippleOpacity.setImmediate(0.22);
}

void DockWindow::fadeRipple(ButtonAnimState &anim, uint64_t nowMs) {
  anim.rippleOpacity.animateTo(0.0, 180.0, EasingType::OutQuad, nowMs);
}

void DockWindow::openContextMenuForSlot(const LayoutSlot &slot,
                                        uint64_t nowMs) {
  previewPopup_.hideImmediate();
  folderPopup_.close(nowMs);
  double anchorY = popupAnchorYFromBottom(true);
  double cx = slotScreenCenterX(slot);
  if (slot.kind == LayoutSlot::Kind::Apps) {
    contextMenu_.open(wlOutput(), cx, anchorY, ContextTargetKind::Apps,
                      slot.entry, nowMs);
  } else if (slot.kind == LayoutSlot::Kind::Search) {
    contextMenu_.open(wlOutput(), cx, anchorY, ContextTargetKind::Search,
                      slot.entry, nowMs);
  } else if (slot.kind == LayoutSlot::Kind::AppEntry) {
    ContextTargetKind kind = TaskbarApps::isFolder(slot.entry.appId)
                                 ? ContextTargetKind::Folder
                                 : ContextTargetKind::App;
    contextMenu_.open(wlOutput(), cx, anchorY, kind, slot.entry, nowMs);
  }
}

int DockWindow::findExternalInsertIndex(double localXInApps) const {
  const auto &entries = taskbar_.dockEntries();
  int maxIdx = static_cast<int>(entries.size());
  for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
    if (entries[i].appId == "SEPARATOR") {
      maxIdx = i;
      break;
    }
  }
  double sw = slotWidth();
  if (sw <= 0.0)
    return maxIdx;

  int cur = externalFolderInsertIndex_;
  int idx = 0;
  if (cur >= 0) {
    double gapLeft = cur * sw - 6.0;
    double gapRight = (cur + 1) * sw + 6.0;
    if (localXInApps >= gapLeft && localXInApps <= gapRight)
      idx = cur;
    else if (localXInApps < gapLeft)
      idx = static_cast<int>(std::floor(localXInApps / sw + 0.5));
    else
      idx = static_cast<int>(std::floor((localXInApps - sw) / sw + 0.5));
  } else {
    idx = static_cast<int>(std::floor(localXInApps / sw + 0.5));
  }
  return std::clamp(idx, 0, maxIdx);
}

void DockWindow::handleDndEnter(double x, double y,
                                const std::vector<std::string> &uris) {
  dndHoveringDock_ = true;
  uint64_t now = WaylandApp::nowMs();
  previewPopup_.hideImmediate();
  updateTooltipState(now);

  std::string singlePath = extractSingleLocalPath(uris);
  std::error_code ec;
  if (!singlePath.empty() && fs::exists(singlePath, ec) &&
      fs::is_directory(singlePath, ec)) {
    externalFolderDragActive_ = true;
    externalFolderCandidatePath_ = singlePath;

    std::vector<LayoutSlot> slots;
    double bgX, bgW, bgY, bgH, appsX, appsW;
    computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);
    int idx = findExternalInsertIndex(x - appsX);
    externalFolderInsertIndex_ = idx;
    folderPlaceholderX_.setImmediate(static_cast<double>(idx));
    folderPlaceholderOpacity_.animateTo(1.0, 130.0, EasingType::OutCubic, now);
    dndActivateDueMs_ = 0;
    onModelUpdated(now);
  } else {
    externalFolderDragActive_ = false;
    handleDndMotion(x, y);
  }
  dockSurface_.requestFrame();
}

void DockWindow::handleDndMotion(double x, double y) {
  uint64_t now = WaylandApp::nowMs();
  std::vector<LayoutSlot> slots;
  double bgX, bgW, bgY, bgH, appsX, appsW;
  computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);

  if (externalFolderDragActive_) {
    int nextIdx = findExternalInsertIndex(x - appsX);
    if (nextIdx != externalFolderInsertIndex_) {
      externalFolderInsertIndex_ = nextIdx;
      folderPlaceholderX_.animateTo(static_cast<double>(nextIdx), 140.0,
                                    EasingType::OutCubic, now);
      onModelUpdated(now);
    }
    return;
  }

  int hitIdx = -999;
  const LayoutSlot *hitSlot = nullptr;
  for (const auto &s : slots) {
    if (s.kind == LayoutSlot::Kind::AppEntry && s.entry.appId != "SEPARATOR" &&
        s.rect.contains(x, y)) {
      hitIdx = s.dockEntryIndex;
      hitSlot = &s;
      break;
    }
  }
  if (hitIdx != dndActivateSlotIdx_) {
    dndActivateSlotIdx_ = hitIdx;
    if (hitSlot) {
      dndActivateDueMs_ = now + 300;
    } else {
      dndActivateDueMs_ = 0;
    }
  }
}

void DockWindow::handleDndLeave() {
  uint64_t now = WaylandApp::nowMs();
  dndHoveringDock_ = false;
  dndActivateDueMs_ = 0;
  dndActivateSlotIdx_ = -999;
  externalFolderDragActive_ = false;
  externalFolderCandidatePath_.clear();
  externalFolderInsertIndex_ = -1;
  folderPlaceholderOpacity_.animateTo(0.0, 130.0, EasingType::OutCubic, now);
  onModelUpdated(now);
  dockSurface_.requestFrame();
}

void DockWindow::handleDndDrop(double x, double y,
                               const std::vector<std::string> &uris) {
  uint64_t now = WaylandApp::nowMs();
  dndHoveringDock_ = false;
  dndActivateDueMs_ = 0;
  dndActivateSlotIdx_ = -999;
  updateTooltipState(now);

  if (externalFolderDragActive_) {
    std::string path = !externalFolderCandidatePath_.empty()
                           ? externalFolderCandidatePath_
                           : extractSingleLocalPath(uris);
    int idx = externalFolderInsertIndex_;
    externalFolderDragActive_ = false;
    externalFolderCandidatePath_.clear();
    externalFolderInsertIndex_ = -1;
    folderPlaceholderOpacity_.setImmediate(0.0);
    if (!path.empty()) {
      taskbar_.pinFolder(path, idx, now);
      taskbar_.rebuild(wl_.toplevels(), now);
      onModelUpdated(now);
    }
    return;
  }

  std::vector<LayoutSlot> slots;
  double bgX, bgW, bgY, bgH, appsX, appsW;
  computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);
  for (const auto &s : slots) {
    if (!s.rect.contains(x, y))
      continue;
    if (s.kind == LayoutSlot::Kind::Apps) {
      std::string p = extractSingleLocalPath(uris);
      std::error_code ec;
      if (!p.empty() && fs::exists(p, ec) && fs::is_directory(p, ec)) {
        taskbar_.pinFolder(p, -1, now);
        taskbar_.rebuild(wl_.toplevels(), now);
        onModelUpdated(now);
      }
      return;
    }
    if (s.kind == LayoutSlot::Kind::AppEntry && s.entry.appId != "SEPARATOR") {
      if (TaskbarApps::isFolder(s.entry.appId)) {
        std::string fPath = TaskbarApps::folderPathForId(s.entry.appId);
        for (const auto &u : uris) {
          std::string p = decodeUriToPath(u);
          if (!p.empty() && p != fPath) {
            DesktopEntries::execDetached({"gio", "copy", p, fPath});
          }
        }
        return;
      }
      if (!s.entry.toplevels.empty()) {
        wl_.activateToplevel(s.entry.toplevels[0]->id);
      } else if (auto de = desktop_.heuristicLookup(s.entry.appId)) {
        DesktopEntries::executeCommand(de->exec, de->path, de->icon, de->name,
                                       de->desktopPath);
      }
      return;
    }
  }

  // Fallback: drop on dock background pins directory
  std::string p = extractSingleLocalPath(uris);
  std::error_code ec;
  if (!p.empty() && fs::exists(p, ec) && fs::is_directory(p, ec)) {
    taskbar_.pinFolder(p, -1, now);
    taskbar_.rebuild(wl_.toplevels(), now);
    onModelUpdated(now);
  }
}

} // namespace ldock::ui

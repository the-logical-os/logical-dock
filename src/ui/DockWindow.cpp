#include "ui/DockWindow.hpp"
#include "core/UriUtils.hpp"

#include <logical-core/Time.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <malloc.h>
#include <unordered_set>

namespace fs = std::filesystem;

namespace ldock::ui {

namespace {

constexpr double kTwoPi = 6.28318530718;

void drawDockTileVisual(ltk::Painter &p, const ltk::Rect &r,
                        const ltk::Theme &theme, bool squircle, double scale,
                        double tileSize, double squircleRadius,
                        double squircleIconSize, double normalIconSize,
                        bool isApps, bool isFolder, bool isFolderOpen,
                        bool isHovered, bool hasWindows, bool monochromeIcons,
                        const ProgressInfo &pi, double progressVal,
                        double entranceY, double entranceOpacity,
                        double entranceScale, double iconY, double iconScale,
                        double magScale, double hoverLift, double rippleRadius,
                        double rippleOpacity, double rippleCX, double rippleCY,
                        double squircleDotSize, double squircleDotActive,
                        double folderBarWidth, const double dotWidths[3],
                        const double dotActives[3], uint64_t nowMs,
                        const ltk::Image &iconImg,
                        const ltk::Image &backdropImg) {
  if (entranceOpacity <= 0.005)
    return;

  const double bx = r.x;
  const double by = r.y;
  const double bw = r.w;
  const double bh = r.h;

  p.save();
  p.translate(bx + bw * 0.5, by + bh + entranceY);
  p.scale(entranceScale, entranceScale);
  p.translate(-(bx + bw * 0.5), -(by + bh));

  const bool useGroup = (entranceOpacity < 0.999);
  if (useGroup)
    p.beginLayer();

  const double topBottomInset = squircle ? 0.0 : (4.0 * scale);
  const ltk::Rect bgRect{bx, by + topBottomInset, bw,
                         std::max(4.0, bh - topBottomInset * 2.0)};
  const ltk::CornerRadii bgR(squircle ? squircleRadius
                                      : (theme.radiusXs * scale));

  if (!squircle && (isHovered || isFolderOpen)) {
    p.fillRoundedRect(bgRect, bgR,
                      Color::transparentize(theme.onLayer0, 0.92));
  }
  if (!squircle && rippleOpacity > 0.005) {
    p.save();
    p.clipRoundedRect(bgRect, bgR);
    Color rc = Color::transparentize(theme.onLayer0, 0.88);
    p.fillCircle(bx + rippleCX, by + rippleCY, rippleRadius,
                 rc.withAlpha(rc.a * rippleOpacity));
    p.restore();
  }

  const double liftY =
      (squircle && (hasWindows || isFolderOpen || pi.active)) ? (2.0 * scale)
                                                              : 0.0;
  const double tileW = squircle ? tileSize : normalIconSize;
  const double tileH = tileW;
  const double tileCX = bx + bw * 0.5;
  const double tileCY = by + bh * 0.5 + iconY - liftY + hoverLift;
  const double tileX = tileCX - tileW * 0.5;
  const double tileY = tileCY - tileH * 0.5;
  const double totalScale = iconScale * magScale;

  p.save();
  p.translate(tileCX, tileCY);
  p.scale(totalScale, totalScale);
  p.translate(-tileCX, -tileCY);

  if (squircle) {
    const ltk::Rect tileRect{tileX, tileY, tileW, tileH};
    const ltk::CornerRadii sqR(squircleRadius);
    p.save();
    p.clipRoundedRect(tileRect, sqR);

    if (isApps) {
      p.fillRect(tileRect, theme.primary.withAlpha(0.28));
    } else if (backdropImg) {
      p.drawImage(backdropImg, tileRect, ltk::ImageFit::Fill);
    }

    p.fillRect(tileRect, Color::transparentize(theme.onLayer0, 0.90));
    if (isHovered) {
      p.fillRect(tileRect, Color::transparentize(theme.onLayer0, 0.92));
    }
    if (rippleOpacity > 0.005) {
      Color rc = Color::transparentize(theme.onLayer0, 0.88);
      p.fillCircle(tileX + (rippleCX - (bw - tileW) * 0.5),
                   tileY + (rippleCY - (bh - tileH) * 0.5), rippleRadius,
                   rc.withAlpha(rc.a * rippleOpacity));
    }
    p.restore();

    Color brCol = isFolderOpen
                      ? theme.primary
                      : Color::transparentize(theme.onLayer0, 0.89);
    p.strokeRoundedRect(tileRect, sqR, brCol, isFolderOpen ? 1.5 : 1.0);
  }

  const double fgSize = squircle ? squircleIconSize : normalIconSize;
  const ltk::Rect fgRect{tileCX - fgSize * 0.5, tileCY - fgSize * 0.5, fgSize,
                         fgSize};
  if (isApps) {
    p.drawIcon("apps", tileCX, tileCY,
               {.sizePx = tileSize * (squircle ? 0.57 : 0.52),
                .color = theme.onLayer0,
                .family = theme.fontIcon});
  } else if (iconImg) {
    (void)monochromeIcons;
    p.drawImage(iconImg, fgRect, ltk::ImageFit::Contain);
  } else {
    p.drawIcon(isFolder ? "folder" : "apps", tileCX, tileCY,
               {.sizePx = fgSize * 0.82,
                .color = isFolder ? theme.primary : theme.onLayer0,
                .fill = isFolder ? 1.0 : 0.0,
                .family = theme.fontIcon});
  }
  p.restore();

  const bool anyDotAnimating =
      !isApps &&
      (dotWidths[0] > 0.2 || dotWidths[1] > 0.2 || dotWidths[2] > 0.2 ||
       folderBarWidth > 0.2);
  if (pi.active || hasWindows || isFolderOpen || anyDotAnimating) {
    const double indBottomMargin = (squircle ? 2.0 : 6.5) * scale;
    const double indCY =
        by + bh - indBottomMargin - ((squircle ? 5.0 : 3.0) * scale) * 0.5;
    if (pi.active) {
      const double tw = 32.0 * scale;
      const double th = 3.5 * scale;
      const double tx = tileCX - tw * 0.5;
      const double ty = indCY - th * 0.5;
      const ltk::Rect trackRect{tx, ty, tw, th};
      const ltk::CornerRadii trackR(th * 0.5);
      p.save();
      p.fillRoundedRect(trackRect, trackR, theme.layer2);
      p.clipRoundedRect(trackRect, trackR);
      if (!pi.indeterminate && pi.progress >= 0.0) {
        double fw = std::max(th, tw * std::clamp(progressVal, 0.0, 1.0));
        p.fillRoundedRect({tx, ty, fw, th}, trackR, theme.primary);
      } else {
        double rw = 10.0 * scale;
        double phase = static_cast<double>(nowMs % 900) / 900.0;
        double k = evalEasing(EasingType::InOutSine, phase);
        double rx = tx - rw + (tw + rw) * k;
        p.fillRoundedRect({rx, ty, rw, th}, trackR, theme.primary);
      }
      p.restore();
    } else if (squircle) {
      if (hasWindows || isFolderOpen) {
        double ds = squircleDotSize * scale;
        Color dc =
            Color::mix(theme.primary,
                       Color::transparentize(theme.onLayer0, 0.35),
                       squircleDotActive);
        p.fillRoundedRect({tileCX - ds * 0.5, indCY - ds * 0.5, ds, ds},
                          ltk::CornerRadii(ds * 0.5), dc);
      }
    } else if (isFolder) {
      double fw = folderBarWidth * scale;
      if (fw > 0.2) {
        double fh = 3.0 * scale;
        p.fillRoundedRect({tileCX - fw * 0.5, indCY - fh * 0.5, fw, fh},
                          ltk::CornerRadii(fh * 0.5), theme.primary);
      }
    } else {
      double sp = 3.0 * scale;
      double dh = 3.0 * scale;
      int visIdx[3]{};
      int visCount = 0;
      for (int di = 0; di < 3; ++di) {
        if (dotWidths[di] > 0.2)
          visIdx[visCount++] = di;
      }
      if (visCount > 0) {
        double totalW = 0.0;
        double ws[3]{};
        double gaps[2]{};
        for (int k = 0; k < visCount; ++k) {
          int di = visIdx[k];
          ws[k] = dotWidths[di] * scale;
          totalW += ws[k];
          if (k + 1 < visCount) {
            int nextDi = visIdx[k + 1];
            double gapFactor =
                std::clamp(std::min(dotWidths[di], dotWidths[nextDi]) / 6.0,
                           0.0, 1.0);
            gaps[k] = sp * gapFactor;
            totalW += gaps[k];
          }
        }
        double dx = tileCX - totalW * 0.5;
        Color inactiveCol = Color::transparentize(theme.onLayer0, 0.45);
        for (int k = 0; k < visCount; ++k) {
          int di = visIdx[k];
          double alphaScale = std::clamp(dotWidths[di] / 6.0, 0.0, 1.0);
          Color dc = Color::mix(theme.primary, inactiveCol, dotActives[di]);
          dc.a *= alphaScale;
          double w = ws[k];
          double rad = std::min(dh * 0.5, w * 0.5);
          p.fillRoundedRect({dx, indCY - dh * 0.5, w, dh},
                            ltk::CornerRadii(rad), dc);
          if (k + 1 < visCount)
            dx += w + gaps[k];
        }
      }
    }
  }

  if (useGroup)
    p.endLayer(entranceOpacity);
  p.restore();
}

} // namespace

DockWindow::DockWindow(ltk::wayland::AppLoop &wl,
                       ltk::wayland::ForeignToplevelManager &toplevels,
                       ConfigManager &cfg, IconTheme &icons,
                       DesktopEntries &desktop, TaskbarApps &taskbar,
                       HyprlandClient &hypr, ProgressTracker &progress,
                       ltk::wayland::OutputInfo *output)
    : wl_(wl), toplevels_(toplevels), cfg_(cfg), icons_(icons),
      desktop_(desktop), taskbar_(taskbar), hypr_(hypr), progress_(progress),
      output_(output), dockSurface_(wl), dockHost_(wl, dockSurface_, cfg.theme()),
      dragOverlaySurface_(wl),
      dragOverlayHost_(wl, dragOverlaySurface_, cfg.theme()),
      previewPopup_(wl, toplevels, cfg, icons, desktop),
      contextMenu_(wl, toplevels, cfg, icons, desktop, taskbar, hypr),
      folderPopup_(wl, cfg, icons, taskbar) {
  outputName_ = output ? output->name : "";
  startupMs_ = lcore::steadyNowMs();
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

  dockHost_.setBuild([this](ltk::UiContext &ui) { buildDockUi(ui); });
  dockHost_.onBeforePointerMotion = [this](double x, double y) {
    dockHovered_ = true;
    handlePointerMotion(x, y);
    return true;
  };
  dockHost_.onBeforePointerLeave = [this]() { handlePointerLeave(); };
  dockHost_.onBeforePointerButton =
      [this](const ltk::wayland::PointerButtonEvent &ev) {
        handlePointerButton(ev.button, ev.pressed, ev.x, ev.y);
        return true;
      };

  auto hostEnter = dockSurface_.onPointerEnter;
  dockSurface_.onPointerEnter = [this, hostEnter = std::move(hostEnter)](
                                    double x, double y) {
    if (hostEnter)
      hostEnter(x, y);
    dockHovered_ = true;
    handlePointerMotion(x, y);
    dockHost_.requestRedraw();
  };
  auto hostPaint = dockSurface_.onPaint;
  dockSurface_.onPaint = [this, hostPaint = std::move(hostPaint)](
                             const ltk::wayland::PixelBufferView &buf) {
    if (hostPaint)
      hostPaint(buf);
    if (dockHovered_ || isDraggingApp_ || isResizingDock_)
      wl_.setCursor(desiredCursor_);
  };

  dockSurface_.onConfigured = [this](int, int) {
    cachedSurfBottomOffset_ =
        hypr_.layerBottomOffset(outputName_, "logical-dock");
    updateInputRegionAndExclusiveZone();
    dockHost_.requestRedraw();
  };
  dockSurface_.dnd.onEnter = [this](double x, double y,
                                    const std::vector<std::string> &mimes) {
    dndX_ = x;
    dndY_ = y;
    for (const auto &m : mimes) {
      if (m == "text/uri-list")
        return std::string("text/uri-list");
    }
    return std::string();
  };
  dockSurface_.dnd.onEnterData = [this](double x, double y,
                                        const std::string &,
                                        const std::string &data) {
    handleDndEnter(x, y, parseUriList(data));
  };
  dockSurface_.dnd.onMotion = [this](double x, double y) {
    dndX_ = x;
    dndY_ = y;
    handleDndMotion(x, y);
  };
  dockSurface_.dnd.onLeave = [this]() { handleDndLeave(); };
  dockSurface_.dnd.onDrop = [this](const std::string &,
                                   const std::string &data) {
    handleDndDrop(dndX_, dndY_, parseUriList(data));
  };

  dragOverlayHost_.setBuild(
      [this](ltk::UiContext &ui) { buildDragOverlayUi(ui); });

  previewPopup_.onVisibilityChanged = [this]() {
    updateTooltipState(lcore::steadyNowMs());
    requestRedraw();
  };
  contextMenu_.onVisibilityChanged = [this]() {
    updateTooltipState(lcore::steadyNowMs());
    requestRedraw();
  };
  contextMenu_.onModelChanged = [this]() {
    rebuildModelFromToplevels(lcore::steadyNowMs());
  };
  contextMenu_.onBrowseFolderRequested =
      [this](const std::string &folderAppId) {
        std::vector<LayoutSlot> slots;
        double bgX, bgW, bgY, bgH, appsX, appsW;
        computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);
        for (const auto &s : slots) {
          if (s.kind == LayoutSlot::Kind::AppEntry &&
              s.entry.appId == folderAppId) {
            folderPopup_.openForFolder(
                dockSurface_.zwlrLayerSurface(),
                static_cast<int>(std::round(s.rect.x + s.rect.w * 0.5)),
                static_cast<int>(std::round(bgY)), folderAppId,
                lcore::steadyNowMs());
            break;
          }
        }
      };
  folderPopup_.onVisibilityChanged = [this]() {
    uint64_t now = lcore::steadyNowMs();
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
  dockSurface_.onConfigured = nullptr;

  previewPopup_.hideImmediate();
  contextMenu_.hideImmediate();
  folderPopup_.hideImmediate();
  dragOverlaySurface_.destroy();
  dockSurface_.destroy();
}

void DockWindow::computeDesiredSurfaceSize(int &outW, int &outH) const {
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
  outH = static_cast<int>(
      std::ceil(maxH + kDockElevation + DockMetrics::kHyprlandGapsOut +
                kSurfaceTopExtra));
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
    dockSurface_.commit();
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
  ltk::wayland::LayerSurfaceConfig lcfg;
  lcfg.output = wlOutput();
  lcfg.layer = ltk::wayland::Layer::Overlay;
  lcfg.anchor = ltk::wayland::Anchor::Bottom;
  lcfg.width = targetDockSurfW_;
  lcfg.height = targetDockSurfH_;
  lcfg.ns = "logical-dock";
  lcfg.keyboard = ltk::wayland::KeyboardInteractivity::None;
  dockSurface_.create(lcfg);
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
         DockMetrics::kHyprlandGapsOut;
}

bool DockWindow::computeRevealTarget(double &outTargetBottomOffset) const {
  const auto &cfg = cfg_.config();
  double activeH =
      effectiveDockHeight() + kDockElevation + DockMetrics::kHyprlandGapsOut;
  if (!cfg.enable) {
    outTargetBottomOffset = activeH + 1.0;
    return false;
  }
  bool fs = hypr_.monitorHasFullscreen(outputName_);
  bool hideForFs = fs && cfg.hideWhenFullscreen;
  bool allowHover = cfg.hoverToReveal || hideForFs;
  bool hoverReveal = allowHover && (dockHovered_ || dndHoveringDock_);
  bool interactionReveal =
      previewPopup_.isVisible() || contextMenu_.isVisible() ||
      folderPopup_.isVisible() || externalFolderDragActive_ ||
      dragSourceIndex_ != -1 || isResizingDock_;

  bool anyActiveToplevel = false;
  for (const auto &tl : toplevels_.toplevels()) {
    if (tl.activated) {
      anyActiveToplevel = true;
      break;
    }
  }
  bool reveal = hideForFs ? (hoverReveal || interactionReveal)
                          : (pinned_ || hoverReveal || interactionReveal ||
                             !anyActiveToplevel);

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
      effectiveDockHeight() + kDockElevation + DockMetrics::kHyprlandGapsOut;
  double hiddenThreshold = activeH - cfg_.config().hoverRegionHeight - 1.0;
  return bottomMarginAnim_.running() ||
         (bottomMarginAnim_.value() < hiddenThreshold);
}

double DockWindow::getVisualShiftForIndex(int dockIdx) const {
  if (dockIdx < 0)
    return 0.0;
  double sw = slotWidth();
  if (externalFolderDragActive_ && externalFolderInsertIndex_ >= 0)
    return (dockIdx >= externalFolderInsertIndex_) ? sw : 0.0;
  if (dragSourceIndex_ != -1 && dragOutsideDock_)
    return (dockIdx > dragSourceIndex_) ? -sw : 0.0;
  if (dragSourceIndex_ == -1 || dragTargetIndex_ == -1 ||
      dockIdx == dragSourceIndex_)
    return 0.0;
  if (dragSourceIndex_ < dragTargetIndex_) {
    if (dockIdx > dragSourceIndex_ && dockIdx <= dragTargetIndex_)
      return -sw;
  } else if (dragSourceIndex_ > dragTargetIndex_) {
    if (dockIdx >= dragTargetIndex_ && dockIdx < dragSourceIndex_)
      return sw;
  }
  return 0.0;
}

void DockWindow::syncAppsExtraWidth(uint64_t nowMs) {
  double targetExtra = 0.0;
  if (externalFolderDragActive_)
    targetExtra = slotWidth();
  else if (dragOutsideDock_ && dragSourceIndex_ != -1)
    targetExtra = -slotWidth();
  if (isResizingDock_)
    appsExtraWidthAnim_.setImmediate(targetExtra);
  else if (std::abs(appsExtraWidthAnim_.target() - targetExtra) > 0.2)
    appsExtraWidthAnim_.animateTo(targetExtra, SpringSpec::PixelFast(), nowMs);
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
          st.progressWidth.animateTo(frac, SpringSpec::defaultEffects(), nowMs);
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
    if (nextKey != tooltipSlotKey_ && tooltipProgress_.value() < 0.05)
      tooltipProgress_.setImmediate(0.0);
    tooltipSlotKey_ = nextKey;
    tooltipText_ = nextText;
    tooltipCenterX_ = nextCenterX;
    tooltipProgress_.animateTo(1.0, SpringSpec::fastEffects(), nowMs);
  } else {
    tooltipSlotKey_.clear();
    tooltipProgress_.animateTo(0.0, SpringSpec::fastEffects(), nowMs);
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
    if (isDraggingApp_ && dragSourceIndex_ == i)
      st.shiftX.setImmediate(0.0);
    else
      st.shiftX.animateTo(targetShift, SpringSpec::PixelFast(), nowMs);
  }

  for (auto it = animStates_.begin(); it != animStates_.end();) {
    if (activeKeys.find(it->first) == activeKeys.end())
      it = animStates_.erase(it);
    else
      ++it;
  }

  syncAppsExtraWidth(nowMs);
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
  dockHost_.requestRedraw();
}

void DockWindow::onToplevelTitleChanged(
    const std::shared_ptr<ToplevelInfo> &tl) {
  if (!tl)
    return;
  previewPopup_.onToplevelTitleChanged(tl->id, tl->title);

  bool relevant = false;
  for (const auto &e : taskbar_.dockEntries()) {
    for (const auto &etl : e.toplevels) {
      if (etl && etl->id == tl->id) {
        relevant = true;
        break;
      }
    }
    if (relevant)
      break;
  }
  if (relevant) {
    uint64_t now = lcore::steadyNowMs();
    if (syncProgressAnimations(now) && isRevealedOnScreen())
      dockHost_.requestRedraw();
  }
}

void DockWindow::onProgressUpdated(uint64_t nowMs) {
  if (syncProgressAnimations(nowMs) && isRevealedOnScreen())
    dockHost_.requestRedraw();
}

void DockWindow::onConfigOrThemeChanged(uint64_t nowMs) {
  const auto &cfg = cfg_.config();
  dockHost_.setTheme(cfg_.theme());
  dragOverlayHost_.setTheme(cfg_.theme());
  previewPopup_.setTheme(cfg_.theme());
  contextMenu_.setTheme(cfg_.theme());
  folderPopup_.setTheme(cfg_.theme());

  if (!cfg.enable) {
    previewPopup_.hideImmediate();
    contextMenu_.hideImmediate();
    folderPopup_.hideImmediate();
  }
  if (!isResizingDock_) {
    effectiveHeightAnim_.animateTo(cfg.height, SpringSpec::PixelFast(), nowMs);
  }
  double scale = cfg.height / 56.0;
  double sw = 0.0;
  if (cfg.searchStyle == "icon")
    sw = 42.0 * scale + (cfg.squircleTiles ? 2.0 : 4.0) * scale;
  else if (cfg.searchStyle == "pill")
    sw = 146.0 * scale;
  else if (cfg.searchStyle == "input")
    sw = 210.0 * scale;
  searchWidthAnim_.animateTo(sw, SpringSpec::PixelFast(), nowMs);

  syncSurfaceSize();
  updateInputRegionAndExclusiveZone();
  dockHost_.requestRedraw();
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
      effectiveDockHeight() + kDockElevation + DockMetrics::kHyprlandGapsOut;
  double dockAreaY = surfH - activeH + bottomMarginAnim_.value();
  outDockBgY = dockAreaY + kDockElevation;
  outDockBgH = effectiveDockHeight();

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
    ++visApps;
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

  {
    LayoutSlot s;
    s.kind = LayoutSlot::Kind::Pin;
    double ph = (pinPressed_ ? 55.0 : 35.0) * scale;
    s.rect = {curX, outDockBgY + (outDockBgH - ph) * 0.5, pinW, ph};
    s.baseX = s.rect.x;
    outSlots.push_back(s);
    curX += pinW + rowSpacing;
  }
  {
    LayoutSlot s;
    s.kind = LayoutSlot::Kind::DockResizeSep;
    double sepMargin = pad + theme.radiusMd * scale;
    s.rect = {curX, outDockBgY + sepMargin, sepW,
              std::max(8.0, outDockBgH - sepMargin * 2.0)};
    s.baseX = s.rect.x;
    outSlots.push_back(s);
    curX += sepW + rowSpacing;
  }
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
  if (searchW > 0.5) {
    LayoutSlot s;
    s.kind = LayoutSlot::Kind::Search;
    s.rect = {curX, outDockBgY, searchW, outDockBgH};
    s.baseX = s.rect.x;
    outSlots.push_back(s);
    curX += searchW + rowSpacing;
  }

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
      if (auto it = animStates_.find(e.appId); it != animStates_.end())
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
  bool changed = false;
  if (!cfg.enable) {
    if (lastExclusiveZone_ != 0) {
      lastExclusiveZone_ = 0;
      dockSurface_.setExclusiveZone(0);
      changed = true;
    }
    if (dockSurface_.clearInputRegion())
      changed = true;
    if (changed)
      dockSurface_.commit();
    return;
  }
  int ez = pinned_ ? static_cast<int>(
                         std::round(cfg.height + DockMetrics::kHyprlandGapsOut))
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
  int rx = std::clamp(static_cast<int>(std::floor(bgX - kDockElevation)), 0,
                      surfW);
  int ry = std::clamp(static_cast<int>(std::floor(bgY - kDockElevation)), 0,
                      surfH);
  int rw = std::clamp(static_cast<int>(std::ceil(bgW + kDockElevation * 2.0)),
                      0, surfW - rx);
  int rh = std::clamp(
      static_cast<int>(
          std::ceil(bgH + kDockElevation + DockMetrics::kHyprlandGapsOut + 2.0)),
      0, surfH - ry);

  if (dockSurface_.setInputRect(rx, ry, rw, rh))
    changed = true;
  if (changed)
    dockSurface_.commit();
}

void DockWindow::tick(uint64_t nowMs) {
  if (startupStaggerActive_ && (nowMs - startupMs_) >= 1200) {
    startupStaggerActive_ = false;
    malloc_trim(0);
  }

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
              folderPopup_.openForFolder(
                  dockSurface_.zwlrLayerSurface(),
                  static_cast<int>(std::round(s.rect.x + s.rect.w * 0.5)),
                  static_cast<int>(std::round(bgY)), e.appId, nowMs);
              break;
            }
          }
        } else if (!e.toplevels.empty()) {
          toplevels_.activate(e.toplevels[0]->id);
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
      bottomMarginAnim_.animateTo(targetBottomOffset, SpringSpec::PixelSmooth(),
                                  nowMs);
      anim = true;
      layoutAnim = true;
    }
    if (bottomMarginAnim_.update(nowMs)) {
      anim = true;
      layoutAnim = true;
    }
  } else if (std::abs(bottomMarginAnim_.value() - targetBottomOffset) > 0.01) {
    bottomMarginAnim_.setImmediate(targetBottomOffset);
    layoutAnim = true;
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
  anim |= folderPlaceholderX_.update(nowMs);
  anim |= folderPlaceholderOpacity_.update(nowMs);
  anim |= tooltipProgress_.update(nowMs);

  if (dragSnapActive_) {
    bool sx = dragSnapX_.update(nowMs);
    bool sy = dragSnapY_.update(nowMs);
    dragOverlayX_ = dragSnapX_.value();
    dragOverlayY_ = dragSnapY_.value();
    if (!sx && !sy) {
      bool commit = snapCommitPending_;
      int fromIdx = dragSourceIndex_;
      int toIdx = dragTargetIndex_;
      dragSnapActive_ = false;
      dragFloatingActive_ = false;
      snapCommitPending_ = false;
      draggingAppId_.clear();
      dragSourceIndex_ = -1;
      dragTargetIndex_ = -1;
      dragOutsideDock_ = false;
      appsExtraWidthAnim_.setImmediate(0.0);
      for (auto &kv : animStates_)
        kv.second.shiftX.setImmediate(0.0);
      if (commit && fromIdx != -1 && toIdx != -1 && fromIdx != toIdx) {
        taskbar_.reorderDockEntry(fromIdx, toIdx, nowMs);
        rebuildModelFromToplevels(nowMs);
      } else {
        onModelUpdated(nowMs);
      }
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
  if (layoutAnim)
    updateInputRegionAndExclusiveZone();
  if (anim || (hasIndeterminateProgress_ && revealed))
    dockHost_.requestRedraw();
}

uint64_t DockWindow::nextWakeupMs(uint64_t nowMs) const {
  uint64_t waitMs = previewPopup_.nextWakeupMs(nowMs);
  waitMs = std::min(waitMs, contextMenu_.nextWakeupMs(nowMs));
  waitMs = std::min(waitMs, folderPopup_.nextWakeupMs(nowMs));

  bool dragAnimRunning = dragSnapActive_ || dragPoofActive_;
  bool dockAnimRunning =
      bottomMarginAnim_.running() || effectiveHeightAnim_.running() ||
      searchWidthAnim_.running() || appsExtraWidthAnim_.running() ||
      folderPlaceholderX_.running() || folderPlaceholderOpacity_.running() ||
      tooltipProgress_.running() ||
      (hasIndeterminateProgress_ && isRevealedOnScreen());

  if (!dockAnimRunning) {
    for (const auto &kv : animStates_) {
      const auto &st = kv.second;
      if (st.entranceY.running() || st.entranceOpacity.running() ||
          st.entranceScale.running() || st.shiftX.running() ||
          st.iconY.running() || st.iconScale.running() ||
          st.progressWidth.running() || st.rippleRadius.running() ||
          st.rippleOpacity.running() || st.popPhase != 0) {
        dockAnimRunning = true;
        break;
      }
    }
  }

  if (dockAnimRunning && dockSurface_.isConfigured() &&
      !dockSurface_.isFramePending()) {
    return 16;
  }
  if (dragAnimRunning &&
      (!dragOverlaySurface_.isCreated() ||
       (dragOverlaySurface_.isConfigured() &&
        !dragOverlaySurface_.isFramePending()))) {
    return 16;
  }
  if (dndActivateDueMs_ > 0)
    waitMs = std::min(waitMs,
                      nowMs < dndActivateDueMs_ ? (dndActivateDueMs_ - nowMs)
                                                : 0);
  if (startupStaggerActive_) {
    uint64_t endMs = startupMs_ + 1200;
    waitMs = std::min(waitMs, nowMs < endMs ? (endMs - nowMs) : 0);
  }
  return waitMs;
}

void DockWindow::requestRedraw() { dockHost_.requestRedraw(); }

void DockWindow::setDesiredCursor(ltk::wayland::CursorKind kind) {
  desiredCursor_ = kind;
  wl_.setCursor(kind);
}

void DockWindow::setPinned(bool pinned) {
  if (pinned_ == pinned)
    return;
  pinned_ = pinned;
  updateInputRegionAndExclusiveZone();
  dockHost_.requestRedraw();
}

void DockWindow::togglePinned() { setPinned(!pinned_); }

void DockWindow::rebuildModelFromToplevels(uint64_t nowMs) {
  if (onRequestModelRebuild) {
    onRequestModelRebuild();
    return;
  }
  std::vector<std::shared_ptr<ToplevelInfo>> tls;
  for (const auto &ft : toplevels_.toplevels()) {
    auto t = std::make_shared<ToplevelInfo>();
    t->id = ft.id;
    t->appId = ft.appId;
    t->title = ft.title;
    t->activated = ft.activated;
    t->minimized = ft.minimized;
    t->maximized = ft.maximized;
    t->fullscreen = ft.fullscreen;
    t->outputs = ft.outputs;
    tls.push_back(std::move(t));
  }
  taskbar_.rebuild(tls, nowMs);
  onModelUpdated(nowMs);
}

std::string
DockWindow::resolveIconForEntry(const TaskbarAppEntry &entry) const {
  if (TaskbarApps::isFolder(entry.appId))
    return taskbar_.folderIconName(TaskbarApps::folderPathForId(entry.appId));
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
    if (auto de = desktop_.heuristicLookup(slot.entry.appId))
      return de->name;
    return DesktopEntries::toTitleCase(slot.entry.appId);
  }
  return "";
}

void DockWindow::buildDockUi(ltk::UiContext &ui) {
  const auto &cfg = cfg_.config();
  const auto &theme = ui.theme();
  const double scale = dockScale();
  const double pad = 5.0 * scale;
  const double rowSpacing = 3.0 * scale;
  const double tileSize = 42.0 * scale;
  const bool squircle = cfg.squircleTiles;
  const double squircleRadius = tileSize * (10.0 / 42.0);
  const double squircleIconSize = tileSize * (28.0 / 42.0);
  const double normalIconSize = tileSize * (34.0 / 42.0);
  const uint64_t now = static_cast<uint64_t>(ui.nowMs());

  std::vector<LayoutSlot> slots;
  double bgX = 0, bgW = 0, bgY = 0, bgH = 0, appsX = 0, appsW = 0;
  computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);

  const double bgRadius = theme.radiusLg * scale;
  const double bottomGap =
      DockMetrics::kHyprlandGapsOut - bottomMarginAnim_.value();

  ui.column({.width = ltk::SizeSpec::Fill(),
             .height = ltk::SizeSpec::Fill(),
             .align = ltk::Align::Center,
             .justify = ltk::Justify::End,
             .transform = {.translate = {0.0, -bottomGap}}},
            [&]() {
              // Tooltip floating 8px above dock pill
              double tipProg = std::clamp(tooltipProgress_.value(), 0.0, 1.0);
              if (tipProg > 0.005 && !tooltipText_.empty()) {
                double maxShift = std::max(0.0, ui.viewportWidth() * 0.5 - 64.0);
                double shiftX =
                    std::clamp(tooltipCenterX_ - ui.viewportWidth() * 0.5,
                               -maxShift, maxShift);
                ui.box({.padding = ltk::Insets::xy(10.0, 5.0),
                        .margin = ltk::Insets::trbl(0.0, 0.0, 8.0, 0.0),
                        .radius = ltk::CornerRadii::all(theme.radiusXs),
                        .bg = theme.tooltip,
                        .opacity = tipProg,
                        .transform = {.translate = {shiftX, 0.0},
                                      .scaleX = tipProg,
                                      .scaleY = tipProg}},
                       [&]() {
                         ui.text(tooltipText_,
                                 {.sizePx = theme.fontSmaller,
                                  .weight = 450,
                                  .family = theme.fontMain,
                                  .color = theme.onTooltip});
                       });
              }

           ui.stack(
               {.width = ltk::SizeSpec::Fixed(bgW),
                .height = ltk::SizeSpec::Fixed(bgH),
                .align = ltk::Align::Start,
                .justify = ltk::Justify::Center},
               [&]() {
                 // Main declarative dock pill
                 ui.row({.id = "dock_pill",
                         .width = ltk::SizeSpec::Fixed(bgW),
                         .height = ltk::SizeSpec::Fixed(bgH),
                         .padding = ltk::Insets::xy(pad, 0.0),
                         .gap = rowSpacing,
                         .align = ltk::Align::Center,
                         .radius = ltk::CornerRadii::all(bgRadius),
                         .bg = theme.layer0,
                         .border = {1.0, theme.layer0Border},
                         .shadow = {7.0, 2.0, theme.shadowSoft}},
                        [&]() {
                          // 1. Pin button
                          auto &appsSt = animForKey("__apps__", -10, now);
                          double pinH =
                              ui.animate("pin_h",
                                         (pinPressed_ ? 55.0 : 35.0) * scale,
                                         SpringSpec::PixelFast());
                          double pinR = ui.animate(
                              "pin_r",
                              (pinPressed_ ? theme.radiusSm : theme.radiusMd) *
                                  scale,
                              SpringSpec::fastSpatial());
                          Color pinBgTarget =
                              pinned_ ? theme.primary
                                      : (pinHovered_ ? theme.layer1Hover
                                                     : theme.layer1);
                          if (pinPressed_)
                            pinBgTarget = pinned_ ? theme.primaryActive
                                                  : theme.layer1Active;
                          Color pinBg = ui.animateColor(
                              "pin_bg", pinBgTarget, SpringSpec::fastEffects());
                          Color pinFg = ui.animateColor(
                              "pin_fg",
                              pinned_ ? theme.onPrimary : theme.onLayer0,
                              SpringSpec::fastEffects());
                          ui.box({.id = "pin_btn",
                                  .width = ltk::SizeSpec::Fixed(35.0 * scale),
                                  .height = ltk::SizeSpec::Fixed(pinH),
                                  .align = ltk::Align::Center,
                                  .justify = ltk::Justify::Center,
                                  .radius = ltk::CornerRadii::all(pinR),
                                  .bg = pinBg,
                                  .opacity = appsSt.entranceOpacity.value(),
                                  .transform =
                                      {.translate =
                                           {0.0, appsSt.entranceY.value()},
                                       .scaleX = appsSt.entranceScale.value(),
                                       .scaleY = appsSt.entranceScale.value()}},
                                 [&]() {
                                   ui.icon("keep",
                                           {.sizePx = theme.fontLarger * scale,
                                            .color = pinFg,
                                            .family = theme.fontIcon});
                                 });

                          // 2. Vertical resize handle
                          bool sepActive = sepHovered_ || isResizingDock_;
                          Color sepColor = ui.animateColor(
                              "sep_bg",
                              sepActive ? theme.primary : theme.outlineVariant,
                              SpringSpec::fastEffects());
                          double sepMargin = pad + theme.radiusMd * scale;
                          ui.box({.id = "resize_sep",
                                  .width = ltk::SizeSpec::Fixed(9.0 * scale),
                                  .height = ltk::SizeSpec::Fixed(
                                      std::max(8.0, bgH - sepMargin * 2.0)),
                                  .align = ltk::Align::Center,
                                  .justify = ltk::Justify::Center},
                                 [&]() {
                                   ui.box({.width = ltk::SizeSpec::Fixed(
                                               sepActive ? 2.0 : 1.0),
                                           .height = ltk::SizeSpec::Fill(),
                                           .radius = ltk::CornerRadii::pill(),
                                           .bg = sepColor});
                                 });

                          // 3. Apps button (unclipped Canvas + spring hover mag)
                          double appsWVal =
                              tileSize + (squircle ? 2.0 : 4.0) * scale;
                          bool appsHov = !isDraggingApp_ &&
                                         dragSourceIndex_ == -1 &&
                                         hoveredKey_ == "__apps__";
                          double appsMag = ui.spring(
                              "apps_mag", appsHov ? 1.12 : 1.0,
                              SpringSpec::SpatialFast());
                          double appsLift = ui.spring(
                              "apps_lift", appsHov ? (-2.5 * scale) : 0.0,
                              SpringSpec::SpatialFast());
                          const ltk::Theme *themePtr = &theme;
                          const bool monoIcons = cfg.monochromeIcons;
                          const double padOut = 16.0 * scale;
                          ui.box({.width = ltk::SizeSpec::Fixed(appsWVal),
                                  .height = ltk::SizeSpec::Fixed(bgH),
                                  .align = ltk::Align::Center,
                                  .justify = ltk::Justify::Center},
                                 [&]() {
                                   ui.canvas(
                                       ltk::SizeSpec::Fixed(appsWVal +
                                                            padOut * 2.0),
                                       ltk::SizeSpec::Fixed(bgH + padOut * 2.0),
                                       [themePtr, squircle, scale, tileSize,
                                        squircleRadius, squircleIconSize,
                                        normalIconSize, appsHov, monoIcons,
                                        appsMag, appsLift, now, padOut,
                                        appsWVal, bgH,
                                        aEy = appsSt.entranceY.value(),
                                        aEo = appsSt.entranceOpacity.value(),
                                        aEs = appsSt.entranceScale.value(),
                                        aIy = appsSt.iconY.value(),
                                        aIs = appsSt.iconScale.value(),
                                        aRr = appsSt.rippleRadius.value(),
                                        aRo = appsSt.rippleOpacity.value(),
                                        aRcx = appsSt.rippleCenterX,
                                        aRcy = appsSt.rippleCenterY](
                                           ltk::Painter &p, ltk::Rect cr) {
                                         ltk::Rect r{cr.x + padOut,
                                                     cr.y + padOut, appsWVal,
                                                     bgH};
                                         const double zDots[3]{0.0, 0.0, 0.0};
                                         ProgressInfo none{};
                                         drawDockTileVisual(
                                             p, r, *themePtr, squircle, scale,
                                             tileSize, squircleRadius,
                                             squircleIconSize, normalIconSize,
                                             true, false, false, appsHov, false,
                                             monoIcons, none, 0.0, aEy, aEo,
                                             aEs, aIy, aIs, appsMag, appsLift,
                                             aRr, aRo, aRcx, aRcy, 4.0, 0.0,
                                             0.0, zDots, zDots, now, {}, {});
                                       },
                                       "apps_btn");
                                 });

                          // 4. Search widget
                          double searchW = isResizingDock_
                                               ? searchWidthAnim_.target()
                                               : searchWidthAnim_.value();
                          if (searchW > 0.5) {
                            double op = appsSt.entranceOpacity.value();
                            if (cfg.searchStyle == "icon") {
                              double bw = squircle ? tileSize : (48.0 * scale);
                              double br = squircle ? squircleRadius
                                                   : (theme.radiusXs * scale);
                              Color bgTarget =
                                  squircle ? Color::transparentize(
                                                 theme.onLayer0, 0.90)
                                           : Color::transparent();
                              if (searchHovered_)
                                bgTarget = Color::transparentize(
                                    theme.onLayer0, squircle ? 0.84 : 0.92);
                              Color bg = ui.animateColor(
                                  "search_bg", bgTarget,
                                  SpringSpec::fastEffects());
                              ui.box(
                                  {.id = "search_btn",
                                   .width = ltk::SizeSpec::Fixed(searchW),
                                   .height = ltk::SizeSpec::Fixed(bgH),
                                   .align = ltk::Align::Center,
                                   .justify = ltk::Justify::Center,
                                   .opacity = op,
                                   .transform =
                                       {.translate =
                                            {0.0, appsSt.entranceY.value()},
                                        .scaleX = appsSt.entranceScale.value(),
                                        .scaleY =
                                            appsSt.entranceScale.value()}},
                                  [&]() {
                                    ui.box({.width = ltk::SizeSpec::Fixed(bw),
                                            .height = ltk::SizeSpec::Fixed(bw),
                                            .align = ltk::Align::Center,
                                            .justify = ltk::Justify::Center,
                                            .radius = ltk::CornerRadii::all(br),
                                            .bg = bg,
                                            .border = {squircle ? 1.0 : 0.0,
                                                       Color::transparentize(
                                                           theme.onLayer0,
                                                           0.89)}},
                                           [&]() {
                                             ui.icon("search",
                                                     {.sizePx =
                                                          tileSize *
                                                          (squircle ? 0.52
                                                                    : 0.57),
                                                      .color = theme.onLayer0,
                                                      .family =
                                                          theme.fontIcon});
                                           });
                                  });
                            } else {
                              double ph = squircle ? tileSize : (36.0 * scale);
                              double pr = squircle ? squircleRadius : (ph * 0.5);
                              Color bg = ui.animateColor(
                                  "search_bg",
                                  searchHovered_ ? theme.layer1Hover
                                                 : theme.layer1,
                                  SpringSpec::fastEffects());
                              Color brd = ui.animateColor(
                                  "search_brd",
                                  searchHovered_
                                      ? Color::transparentize(theme.primary,
                                                              0.55)
                                      : Color::transparentize(
                                            theme.layer0Border, 0.15),
                                  SpringSpec::fastEffects());
                              double ps = ui.animate(
                                  "search_ps", searchPressed_ ? 0.96 : 1.0,
                                  SpringSpec::fastSpatial());
                              ui.box(
                                  {.id = "search_btn",
                                   .width = ltk::SizeSpec::Fixed(searchW),
                                   .height = ltk::SizeSpec::Fixed(bgH),
                                   .padding =
                                       ltk::Insets::xy(3.0 * scale, 0.0),
                                   .align = ltk::Align::Center,
                                   .justify = ltk::Justify::Center,
                                   .opacity = op,
                                   .transform =
                                       {.translate =
                                            {0.0, appsSt.entranceY.value()},
                                        .scaleX =
                                            appsSt.entranceScale.value() * ps,
                                        .scaleY =
                                            appsSt.entranceScale.value() * ps}},
                                  [&]() {
                                    ui.row({.width = ltk::SizeSpec::Fill(),
                                            .height = ltk::SizeSpec::Fixed(ph),
                                            .padding = ltk::Insets::xy(
                                                12.0 * scale, 0.0),
                                            .gap = 8.0 * scale,
                                            .align = ltk::Align::Center,
                                            .radius = ltk::CornerRadii::all(pr),
                                            .bg = bg,
                                            .border = {1.0, brd}},
                                           [&]() {
                                             ui.icon("search",
                                                     {.sizePx = 18.0 * scale,
                                                      .color = theme.onLayer0,
                                                      .family =
                                                          theme.fontIcon});
                                             ui.text("Search",
                                                     {.sizePx = theme.fontSmall *
                                                                scale,
                                                      .weight = 450,
                                                      .family = theme.fontMain,
                                                      .color = theme.subtext,
                                                      .ellipsize = true},
                                                     ltk::SizeSpec::Weight(
                                                         1.0));
                                           });
                                  });
                            }
                          }

                          // 5. Dock apps strip with spring hover magnification
                          const auto &entries = taskbar_.dockEntries();
                          if (!entries.empty() && appsW > 0.5) {
                            bool hasPinned = !cfg.pinnedApps.empty();
                            ui.row(
                                {.id = "apps_strip",
                                 .width = ltk::SizeSpec::Fixed(appsW),
                                 .height = ltk::SizeSpec::Fixed(bgH),
                                 .gap = 2.0 * scale,
                                 .align = ltk::Align::Center},
                                [&]() {
                                  for (int i = 0;
                                       i < static_cast<int>(entries.size());
                                       ++i) {
                                    const auto &e = entries[i];
                                    bool isSep = (e.appId == "SEPARATOR");
                                    if (isSep && !hasPinned)
                                      continue;
                                    auto idGuard = ui.idScope(
                                        isSep ? std::string("__sep__")
                                              : e.appId);
                                    if (isSep) {
                                      double shift = getVisualShiftForIndex(i);
                                      double sepM =
                                          5.0 * scale + theme.radiusMd * scale;
                                      ui.box(
                                          {.width =
                                               ltk::SizeSpec::Fixed(9.0 * scale),
                                           .height = ltk::SizeSpec::Fixed(
                                               std::max(8.0, bgH - sepM * 2.0)),
                                           .align = ltk::Align::Center,
                                           .justify = ltk::Justify::Center,
                                           .transform =
                                               {.translate = {shift, 0.0}}},
                                          [&]() {
                                            ui.box({.width =
                                                        ltk::SizeSpec::Fixed(
                                                            1.0),
                                                    .height =
                                                        ltk::SizeSpec::Fill(),
                                                    .radius =
                                                        ltk::CornerRadii::pill(),
                                                    .bg = theme
                                                              .outlineVariant});
                                          });
                                      continue;
                                    }

                                    double slotW =
                                        tileSize +
                                        (squircle ? 2.0 : 4.0) * scale;
                                    auto &st = animForKey(e.appId, i, now);
                                    bool isBeingDragged =
                                        (isDraggingApp_ || dragSnapActive_) &&
                                        (i == dragSourceIndex_);
                                    if (isBeingDragged) {
                                      ui.fixedSpacer(slotW, bgH);
                                      continue;
                                    }

                                    bool isFolder =
                                        TaskbarApps::isFolder(e.appId);
                                    bool isFolderOpen =
                                        isFolder &&
                                        (folderPopup_.activeAppId() == e.appId);
                                    bool isHov = (!isDraggingApp_ &&
                                                  dragSourceIndex_ == -1 &&
                                                  hoveredKey_ == e.appId);
                                    bool hasWin = !e.toplevels.empty();

                                    // Spring hover magnification across neighbors
                                    double targetMag = 1.0;
                                    double targetLift = 0.0;
                                    if (!isDraggingApp_ && !isResizingDock_ &&
                                        hoveredDockIndex_ >= 0) {
                                      int dist =
                                          std::abs(i - hoveredDockIndex_);
                                      if (dist == 0) {
                                        targetMag = 1.14;
                                        targetLift = -3.0 * scale;
                                      } else if (dist == 1) {
                                        targetMag = 1.06;
                                        targetLift = -1.5 * scale;
                                      }
                                    }
                                    double mag =
                                        ui.spring("hover_mag", targetMag,
                                                  SpringSpec::SpatialFast());
                                    double hoverLift =
                                        ui.spring("hover_lift", targetLift,
                                                  SpringSpec::SpatialFast());

                                    std::string iconName =
                                        resolveIconForEntry(e);
                                    double fgSize = squircle ? squircleIconSize
                                                             : normalIconSize;
                                    int reqPx = std::max(
                                        16,
                                        static_cast<int>(std::round(fgSize)));
                                    ltk::Image iconImg =
                                        (!squircle && cfg.monochromeIcons)
                                            ? icons_.getMonochromeIcon(
                                                  iconName, reqPx,
                                                  theme.primary)
                                            : icons_.getIcon(iconName, reqPx);
                                    ltk::Image bdImg =
                                        squircle ? icons_.getSquircleBackdrop(
                                                       iconName,
                                                       static_cast<int>(
                                                           std::round(
                                                               tileSize)))
                                                 : ltk::Image{};

                                    bool appIsActive = false;
                                    for (const auto &tl : e.toplevels) {
                                      if (tl && tl->activated) {
                                        appIsActive = true;
                                        break;
                                      }
                                    }
                                    int count = std::min(
                                        3, static_cast<int>(e.toplevels.size()));
                                    bool activeDot = appIsActive || isFolderOpen;

                                    double fbarTgt = isFolderOpen ? 16.0 : 0.0;
                                    double sqSzTgt = activeDot ? 5.0 : 4.0;
                                    double sqActTgt = activeDot ? 1.0 : 0.0;
                                    double dotWTgt[3]{0.0, 0.0, 0.0};
                                    double dotATgt[3]{0.0, 0.0, 0.0};
                                    for (int di = 0; di < count; ++di) {
                                      bool act =
                                          e.toplevels[di]->activated ||
                                          (appIsActive && count == 1);
                                      dotWTgt[di] = act ? 16.0 : 6.0;
                                      dotATgt[di] = act ? 1.0 : 0.0;
                                    }

                                    double fbw =
                                        startupStaggerActive_
                                            ? ui.animate(
                                                  "ind_fbar", fbarTgt,
                                                  SpringSpec::PixelFast())
                                            : ui.animateFrom(
                                                  "ind_fbar", 0.0, fbarTgt,
                                                  SpringSpec::PixelFast());
                                    double sds =
                                        startupStaggerActive_
                                            ? ui.animate(
                                                  "ind_sq_sz", sqSzTgt,
                                                  SpringSpec::PixelFast())
                                            : ui.animateFrom(
                                                  "ind_sq_sz", 4.0, sqSzTgt,
                                                  SpringSpec::PixelFast());
                                    double sda =
                                        startupStaggerActive_
                                            ? ui.animate(
                                                  "ind_sq_act", sqActTgt,
                                                  SpringSpec::fastEffects())
                                            : ui.animateFrom(
                                                  "ind_sq_act", 0.0, sqActTgt,
                                                  SpringSpec::fastEffects());
                                    double dws[3]{};
                                    double das[3]{};
                                    static constexpr const char *kDotWKeys[3] = {
                                        "ind_dot_w0", "ind_dot_w1",
                                        "ind_dot_w2"};
                                    static constexpr const char *kDotAKeys[3] = {
                                        "ind_dot_a0", "ind_dot_a1",
                                        "ind_dot_a2"};
                                    for (int di = 0; di < 3; ++di) {
                                      dws[di] =
                                          startupStaggerActive_
                                              ? ui.animate(
                                                    kDotWKeys[di], dotWTgt[di],
                                                    SpringSpec::PixelFast())
                                              : ui.animateFrom(
                                                    kDotWKeys[di], 0.0,
                                                    dotWTgt[di],
                                                    SpringSpec::PixelFast());
                                      das[di] =
                                          startupStaggerActive_
                                              ? ui.animate(
                                                    kDotAKeys[di], dotATgt[di],
                                                    SpringSpec::fastEffects())
                                              : ui.animateFrom(
                                                    kDotAKeys[di], 0.0,
                                                    dotATgt[di],
                                                    SpringSpec::fastEffects());
                                    }
                                    double shift = st.shiftX.value();

                                    ui.box(
                                        {.width = ltk::SizeSpec::Fixed(slotW),
                                         .height = ltk::SizeSpec::Fixed(bgH),
                                         .align = ltk::Align::Center,
                                         .justify = ltk::Justify::Center,
                                         .transform =
                                             {.translate = {shift, 0.0}}},
                                        [&]() {
                                          const ltk::Theme *tPtr = &theme;
                                          const bool mono = cfg.monochromeIcons;
                                          ui.canvas(
                                              ltk::SizeSpec::Fixed(
                                                  slotW + padOut * 2.0),
                                              ltk::SizeSpec::Fixed(
                                                  bgH + padOut * 2.0),
                                              [tPtr, squircle, scale, tileSize,
                                               squircleRadius, squircleIconSize,
                                               normalIconSize, mono, now,
                                               isFolder, isFolderOpen, isHov,
                                               hasWin, mag, hoverLift, iconImg,
                                               bdImg, dws, das, padOut, slotW,
                                               bgH, pi = st.lastProgress,
                                               pv = st.progressWidth.value(),
                                               ey = st.entranceY.value(),
                                               eo = st.entranceOpacity.value(),
                                               es = st.entranceScale.value(),
                                               iy = st.iconY.value(),
                                               is = st.iconScale.value(),
                                               rr = st.rippleRadius.value(),
                                               ro = st.rippleOpacity.value(),
                                               rcx = st.rippleCenterX,
                                               rcy = st.rippleCenterY, sds, sda,
                                               fbw](ltk::Painter &p,
                                                    ltk::Rect cr) {
                                                ltk::Rect r{cr.x + padOut,
                                                            cr.y + padOut,
                                                            slotW, bgH};
                                                drawDockTileVisual(
                                                    p, r, *tPtr, squircle,
                                                    scale, tileSize,
                                                    squircleRadius,
                                                    squircleIconSize,
                                                    normalIconSize, false,
                                                    isFolder, isFolderOpen,
                                                    isHov, hasWin, mono, pi, pv,
                                                    ey, eo, es, iy, is, mag,
                                                    hoverLift, rr, ro, rcx, rcy,
                                                    sds, sda, fbw, dws, das,
                                                    now, iconImg, bdImg);
                                              },
                                              "tile");
                                        });
                                  }
                                });
                          }
                        });

                 // External folder drop placeholder
                 double phOp = folderPlaceholderOpacity_.value();
                 if (phOp > 0.01 && externalFolderInsertIndex_ >= 0) {
                   double pw = (squircle ? 42.0 : 40.0) * scale;
                   double pr = squircle ? (14.0 * scale)
                                        : (theme.radiusSm * scale);
                   double sw = slotWidth();
                   double px =
                       (appsX - bgX) + folderPlaceholderX_.value() * sw +
                       (sw - pw) * 0.5;
                   double sc = phOp > 0.5 ? 1.0 : 0.8;
                   ui.box({.width = ltk::SizeSpec::Fixed(pw),
                           .height = ltk::SizeSpec::Fixed(pw),
                           .align = ltk::Align::Center,
                           .justify = ltk::Justify::Center,
                           .radius = ltk::CornerRadii::all(pr),
                           .bg = Color::transparentize(theme.primary,
                                                       1.0 - 0.15 * phOp),
                           .border = {1.5,
                                      Color::transparentize(theme.primary,
                                                            1.0 - 0.65 * phOp)},
                           .transform = {.translate = {px, 0.0},
                                         .scaleX = sc,
                                         .scaleY = sc}},
                          [&]() {
                            ui.icon("create_new_folder",
                                    {.sizePx = 20.0 * scale,
                                     .color = theme.primary.withAlpha(phOp),
                                     .family = theme.fontIcon});
                          });
                 }
               });
         });
}

void DockWindow::buildSnapshotDock(ltk::UiContext &ui, const DockConfig &cfg,
                                   IconTheme &icons,
                                   const std::vector<SnapshotItem> &items,
                                   bool pinned, int hoveredIndex,
                                   const std::string &tooltipText,
                                   double tooltipCenterOffset) {
  const auto &theme = ui.theme();
  const double scale = cfg.height / 56.0;
  const double pad = 5.0 * scale;
  const double rowSpacing = 3.0 * scale;
  const double tileSize = 42.0 * scale;
  const bool squircle = cfg.squircleTiles;
  const double squircleRadius = tileSize * (10.0 / 42.0);
  const double squircleIconSize = tileSize * (28.0 / 42.0);
  const double normalIconSize = tileSize * (34.0 / 42.0);
  const double bgH = cfg.height;
  const double bgRadius = theme.radiusLg * scale;
  const double padOut = 16.0 * scale;
  const double zeroDots[3]{0, 0, 0};

  ui.column({.width = ltk::SizeSpec::Fill(),
             .height = ltk::SizeSpec::Fill(),
             .padding = ltk::Insets::trbl(0.0, 0.0, 8.0, 0.0),
             .align = ltk::Align::Center,
             .justify = ltk::Justify::End},
            [&]() {
              if (!tooltipText.empty()) {
                ui.box({.padding = ltk::Insets::xy(10.0, 5.0),
                        .margin = ltk::Insets::trbl(0.0, 0.0, 8.0, 0.0),
                        .radius = ltk::CornerRadii::all(theme.radiusXs),
                        .bg = theme.tooltip,
                        .transform = {.translate = {tooltipCenterOffset, 0.0}}},
                       [&]() {
                         ui.text(tooltipText,
                                 {.sizePx = theme.fontSmaller,
                                  .weight = 450,
                                  .family = theme.fontMain,
                                  .color = theme.onTooltip});
                       });
              }

           ui.row({.padding = ltk::Insets::xy(pad, 0.0),
                   .gap = rowSpacing,
                   .align = ltk::Align::Center,
                   .radius = ltk::CornerRadii::all(bgRadius),
                   .bg = theme.layer0,
                   .border = {1.0, theme.layer0Border},
                   .shadow = {7.0, 2.0, theme.shadowSoft}},
                  [&]() {
                    // Pin
                    ui.box({.width = 35.0 * scale,
                            .height = 35.0 * scale,
                            .align = ltk::Align::Center,
                            .justify = ltk::Justify::Center,
                            .radius = ltk::CornerRadii::all(theme.radiusMd *
                                                            scale),
                            .bg = pinned ? theme.primary : theme.layer1},
                           [&]() {
                             ui.icon("keep",
                                     {.sizePx = theme.fontLarger * scale,
                                      .color = pinned ? theme.onPrimary
                                                      : theme.onLayer0,
                                      .family = theme.fontIcon});
                           });
                    // Resize separator
                    ui.box({.width = 9.0 * scale,
                            .height = std::max(8.0, bgH - 2.0 * (pad + theme.radiusMd * scale)),
                            .align = ltk::Align::Center,
                            .justify = ltk::Justify::Center},
                           [&]() {
                             ui.box({.width = 1.0,
                                     .height = ltk::SizeSpec::Fill(),
                                     .radius = ltk::CornerRadii::pill(),
                                     .bg = theme.outlineVariant});
                           });
                    // Apps button
                    const ltk::Theme *tPtr = &theme;
                    const bool mono = cfg.monochromeIcons;
                    double appsW = tileSize + (squircle ? 2.0 : 4.0) * scale;
                    ui.box({.width = ltk::SizeSpec::Fixed(appsW),
                            .height = ltk::SizeSpec::Fixed(bgH),
                            .align = ltk::Align::Center,
                            .justify = ltk::Justify::Center},
                           [&]() {
                             ui.canvas(
                                 appsW + padOut * 2.0, bgH + padOut * 2.0,
                                 [tPtr, squircle, scale, tileSize,
                                  squircleRadius, squircleIconSize,
                                  normalIconSize, mono, zeroDots, padOut, appsW,
                                  bgH](ltk::Painter &p, ltk::Rect cr) {
                                   ltk::Rect r{cr.x + padOut, cr.y + padOut,
                                               appsW, bgH};
                                   ProgressInfo none{};
                                   drawDockTileVisual(
                                       p, r, *tPtr, squircle, scale, tileSize,
                                       squircleRadius, squircleIconSize,
                                       normalIconSize, true, false, false,
                                       false, false, mono, none, 0.0, 0.0, 1.0,
                                       1.0, 0.0, 1.0, 1.0, 0.0, 0.0, 0.0, 0.0,
                                       0.0, 4.0, 0.0, 0.0, zeroDots, zeroDots,
                                       0, {}, {});
                                 },
                                 "snap_apps");
                           });
                    // Search pill
                    if (cfg.searchStyle == "pill" ||
                        cfg.searchStyle == "input") {
                      double pw =
                          (cfg.searchStyle == "input" ? 210.0 : 146.0) * scale;
                      double ph = squircle ? tileSize : (36.0 * scale);
                      double pr = squircle ? squircleRadius : (ph * 0.5);
                      ui.row({.width = pw,
                              .height = ph,
                              .padding = ltk::Insets::xy(12.0 * scale, 0.0),
                              .gap = 8.0 * scale,
                              .align = ltk::Align::Center,
                              .radius = ltk::CornerRadii::all(pr),
                              .bg = theme.layer1,
                              .border = {1.0, Color::transparentize(
                                                  theme.layer0Border, 0.15)}},
                             [&]() {
                               ui.icon("search",
                                       {.sizePx = 18.0 * scale,
                                        .color = theme.onLayer0,
                                        .family = theme.fontIcon});
                               ui.text("Search",
                                       {.sizePx = theme.fontSmall * scale,
                                        .weight = 450,
                                        .family = theme.fontMain,
                                        .color = theme.subtext});
                             });
                    }
                    // Entries
                    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
                      const auto &it = items[i];
                      auto scope = ui.idScope(i + 1);
                      if (it.isSeparator) {
                        ui.box({.width = 9.0 * scale,
                                .height = std::max(8.0, bgH - 2.0 * (pad + theme.radiusMd * scale)),
                                .align = ltk::Align::Center,
                                .justify = ltk::Justify::Center},
                               [&]() {
                                 ui.box({.width = 1.0,
                                         .height = ltk::SizeSpec::Fill(),
                                         .radius = ltk::CornerRadii::pill(),
                                         .bg = theme.outlineVariant});
                               });
                        continue;
                      }
                      double slotW = tileSize + (squircle ? 2.0 : 4.0) * scale;
                      double mag = 1.0, lift = 0.0;
                      if (hoveredIndex >= 0) {
                        int d = std::abs(i - hoveredIndex);
                        if (d == 0) {
                          mag = 1.14;
                          lift = -3.0 * scale;
                        } else if (d == 1) {
                          mag = 1.06;
                          lift = -1.5 * scale;
                        }
                      }
                      double fgSize =
                          squircle ? squircleIconSize : normalIconSize;
                      int reqPx =
                          std::max(16, static_cast<int>(std::round(fgSize)));
                      ltk::Image ic =
                          (!squircle && cfg.monochromeIcons)
                              ? icons.getMonochromeIcon(it.iconName, reqPx,
                                                        theme.primary)
                              : icons.getIcon(it.iconName, reqPx);
                      ltk::Image bd =
                          squircle ? icons.getSquircleBackdrop(
                                         it.iconName,
                                         static_cast<int>(std::round(tileSize)))
                                   : ltk::Image{};
                      double dws[3]{0, 0, 0};
                      double das[3]{0, 0, 0};
                      int wc = std::min(3, it.windowCount);
                      for (int di = 0; di < wc; ++di) {
                        bool act = it.active && di == 0;
                        dws[di] = act ? 16.0 : 6.0;
                        das[di] = act ? 1.0 : 0.0;
                      }
                      bool isHov = (i == hoveredIndex);
                      ui.box({.width = ltk::SizeSpec::Fixed(slotW),
                              .height = ltk::SizeSpec::Fixed(bgH),
                              .align = ltk::Align::Center,
                              .justify = ltk::Justify::Center},
                             [&]() {
                               ui.canvas(
                                   slotW + padOut * 2.0, bgH + padOut * 2.0,
                                   [tPtr, it, isHov, mag, lift, ic, bd, dws,
                                    das, squircle, scale, tileSize,
                                    squircleRadius, squircleIconSize,
                                    normalIconSize, mono, padOut, slotW,
                                    bgH](ltk::Painter &p, ltk::Rect cr) {
                                     ltk::Rect r{cr.x + padOut, cr.y + padOut,
                                                 slotW, bgH};
                                     drawDockTileVisual(
                                         p, r, *tPtr, squircle, scale, tileSize,
                                         squircleRadius, squircleIconSize,
                                         normalIconSize, false, it.isFolder,
                                         false, isHov, it.windowCount > 0, mono,
                                         it.progress, it.progress.progress, 0.0,
                                         1.0, 1.0, 0.0, 1.0, mag, lift, 0.0,
                                         0.0, 0.0, 0.0, it.active ? 5.0 : 4.0,
                                         it.active ? 1.0 : 0.0, 0.0, dws, das,
                                         200, ic, bd);
                                   },
                                   "snap_tile");
                             });
                    }
                  });
         });
}

void DockWindow::updateDragOverlaySurface(bool forceRedraw) {
  bool need = dragFloatingActive_ || dragPoofActive_;
  int left =
      static_cast<int>(std::round(dragOverlayX_ - kDragOverlaySize * 0.5));
  int top =
      static_cast<int>(std::round(dragOverlayY_ - kDragOverlaySize * 0.5));

  if (need && !dragOverlaySurface_.isCreated()) {
    lastDragOverlayLeft_ = left;
    lastDragOverlayTop_ = top;
    lastDragRenderCanRemove_ = dragOutsideCanRemove_;
    ltk::wayland::LayerSurfaceConfig lcfg;
    lcfg.output = wlOutput();
    lcfg.layer = ltk::wayland::Layer::Overlay;
    lcfg.anchor = ltk::wayland::Anchor::Top | ltk::wayland::Anchor::Left;
    lcfg.width = kDragOverlaySize;
    lcfg.height = kDragOverlaySize;
    lcfg.ns = "logical-dock:drag-overlay";
    lcfg.keyboard = ltk::wayland::KeyboardInteractivity::None;
    lcfg.exclusiveZone = -1;
    lcfg.marginTop = top;
    lcfg.marginLeft = left;
    dragOverlaySurface_.create(lcfg);
    dragOverlaySurface_.clearInputRegion();
    dragOverlaySurface_.commit();
    dragOverlayHost_.requestRedraw();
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
      dragOverlayHost_.requestRedraw();
    } else if (posChanged) {
      dragOverlaySurface_.commit();
    }
  }
}

void DockWindow::buildDragOverlayUi(ltk::UiContext &ui) {
  if (!dragFloatingActive_ && !dragPoofActive_)
    return;
  const auto &cfg = cfg_.config();
  const auto &theme = ui.theme();
  const bool squircle = cfg.squircleTiles;
  const double baseTileSize = std::round(cfg.height * 0.75);
  const double squircleRadius = std::round(baseTileSize * 0.24);
  const double iconSize = squircle ? std::round(baseTileSize * 0.67)
                                   : std::round(baseTileSize * 0.81);
  const double tileSize = squircle ? baseTileSize : iconSize;
  const double sc = dragPoofActive_ ? poofScale_.value() : 1.0;
  const double op = dragPoofActive_ ? poofOpacity_.value() : 1.0;
  if (op <= 0.005)
    return;

  ltk::Image ic;
  ltk::Image bd;
  if (!dragOutsideIsApps_ && !dragOutsideIconName_.empty()) {
    int px = static_cast<int>(iconSize);
    ic = (!squircle && cfg.monochromeIcons)
             ? icons_.getMonochromeIcon(dragOutsideIconName_, px, theme.primary)
             : icons_.getIcon(dragOutsideIconName_, px);
    if (squircle)
      bd = icons_.getSquircleBackdrop(dragOutsideIconName_,
                                      static_cast<int>(tileSize));
  }

  const ltk::Theme *tPtr = &theme;
  const bool isAppsOv = dragOutsideIsApps_;
  const bool canRemoveOv = dragOutsideCanRemove_;
  const bool poofOv = dragPoofActive_;
  ui.canvas(ltk::SizeSpec::Fill(), ltk::SizeSpec::Fill(),
            [tPtr, squircle, tileSize, squircleRadius, iconSize, sc, op,
             isAppsOv, canRemoveOv, poofOv, ic, bd](ltk::Painter &p,
                                                    ltk::Rect r) {
              double cx = r.center().x;
              double cy = r.center().y;
              double x = cx - tileSize * 0.5;
              double y = cy - tileSize * 0.5;
              p.save();
              p.translate(cx, cy);
              p.scale(sc, sc);
              p.translate(-cx, -cy);
              bool useGroup = (op < 0.999);
              if (useGroup)
                p.beginLayer();

              if (squircle) {
                ltk::Rect tr{x, y, tileSize, tileSize};
                ltk::CornerRadii sr(squircleRadius);
                p.save();
                p.clipRoundedRect(tr, sr);
                if (isAppsOv)
                  p.fillRect(tr, tPtr->primary.withAlpha(0.28));
                else if (bd)
                  p.drawImage(bd, tr, ltk::ImageFit::Fill);
                p.fillRect(tr, Color::transparentize(tPtr->onLayer0, 0.90));
                p.restore();
                p.strokeRoundedRect(
                    tr, sr, Color::transparentize(tPtr->onLayer0, 0.89), 1.0);
              }
              if (isAppsOv) {
                p.drawIcon("apps", cx, cy,
                           {.sizePx = squircle ? 24.0 : 22.0,
                            .color = tPtr->onLayer0,
                            .family = tPtr->fontIcon});
              } else if (ic) {
                p.drawImage(ic,
                            {cx - iconSize * 0.5, cy - iconSize * 0.5, iconSize,
                             iconSize},
                            ltk::ImageFit::Contain);
              }
              if (canRemoveOv && !poofOv) {
                double bx = x + tileSize - 13.0;
                double by = y + tileSize - 13.0;
                p.fillRoundedRect({bx, by, 18.0, 18.0}, ltk::CornerRadii(9.0),
                                  tPtr->error);
                p.strokeRoundedRect({bx, by, 18.0, 18.0}, ltk::CornerRadii(9.0),
                                    tPtr->layer0, 1.5);
                p.drawIcon("delete", bx + 9.0, by + 9.0,
                           {.sizePx = 12.0,
                            .color = tPtr->onError,
                            .family = tPtr->fontIcon});
              }
              if (useGroup)
                p.endLayer(op);
              p.restore();
            },
            "drag_overlay");
}

void DockWindow::handlePointerLeave() {
  dockHovered_ = false;
  pinHovered_ = false;
  sepHovered_ = false;
  searchHovered_ = false;
  hoveredKey_.clear();
  hoveredDockIndex_ = -999;
  setDesiredCursor(ltk::wayland::CursorKind::Default);
  uint64_t now = lcore::steadyNowMs();
  updateTooltipState(now);
  if (!isDraggingApp_ && !isResizingDock_ && !previewPopup_.containsPointer())
    previewPopup_.scheduleHide(now);
  dockHost_.requestRedraw();
}

void DockWindow::handlePointerMotion(double x, double y) {
  pointerX_ = x;
  pointerY_ = y;
  uint64_t now = lcore::steadyNowMs();

  if (isResizingDock_) {
    double distFromBottom = dockSurface_.height() - y;
    double delta = distFromBottom - resizeStartDistFromBottom_;
    dragDockHeight_ = std::clamp(resizeStartDockHeight_ + delta, 42.0, 96.0);
    updateTooltipState(now);
    updateInputRegionAndExclusiveZone();
    dockHost_.requestRedraw();
    return;
  }

  std::vector<LayoutSlot> slots;
  double bgX, bgW, bgY, bgH, appsX, appsW;
  computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);

  if (pointerDown_ && pressedButton_ == ltk::kMouseLeft &&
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
          setDesiredCursor(ltk::wayland::CursorKind::Grabbing);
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
        if (rawDelta > currentDelta + 0.58)
          newDelta = static_cast<int>(std::floor(rawDelta + 0.42));
        else if (rawDelta < currentDelta - 0.58)
          newDelta = static_cast<int>(std::ceil(rawDelta - 0.42));
        const auto &entries = taskbar_.dockEntries();
        int maxIdx = static_cast<int>(entries.size()) - 1;
        int candidate =
            std::clamp(dragSourceIndex_ + newDelta, 0, std::max(0, maxIdx));
        if (candidate >= 0 && candidate <= maxIdx &&
            entries[candidate].appId == "SEPARATOR") {
          if (newDelta > currentDelta && candidate + 1 <= maxIdx)
            candidate += 1;
          else if (newDelta < currentDelta && candidate - 1 >= 0)
            candidate -= 1;
          else
            candidate = dragTargetIndex_;
        }
        dragTargetIndex_ = candidate;
      }
      if (prevTarget != dragTargetIndex_ || prevOutside != dragOutsideDock_)
        onModelUpdated(now);
      dockHost_.requestRedraw();
      return;
    }
  }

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
    setDesiredCursor(ltk::wayland::CursorKind::ResizeNS);
  else if (nextPinHov || nextSearchHov || !nextHovKey.empty())
    setDesiredCursor(ltk::wayland::CursorKind::Pointer);
  else
    setDesiredCursor(ltk::wayland::CursorKind::Default);

  bool changed = (nextPinHov != pinHovered_ || nextSepHov != sepHovered_ ||
                  nextSearchHov != searchHovered_ || nextHovKey != hoveredKey_);
  pinHovered_ = nextPinHov;
  sepHovered_ = nextSepHov;
  searchHovered_ = nextSearchHov;
  hoveredKey_ = nextHovKey;
  hoveredDockIndex_ = nextHovIdx;

  if (changed)
    updateTooltipState(now);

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
    dockHost_.requestRedraw();
}

void DockWindow::handlePointerButton(uint32_t button, bool pressed, double x,
                                     double y) {
  handlePointerMotion(x, y);
  uint64_t now = lcore::steadyNowMs();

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

    if (hit && hit->kind == LayoutSlot::Kind::Pin &&
        button == ltk::kMouseLeft) {
      pinPressed_ = true;
      pressedKey_ = "__pin__";
      dockHost_.requestRedraw();
      return;
    }
    if (hit && hit->kind == LayoutSlot::Kind::DockResizeSep &&
        button == ltk::kMouseLeft) {
      isResizingDock_ = true;
      syncSurfaceSize();
      resizeStartDistFromBottom_ = dockSurface_.height() - y;
      resizeStartDockHeight_ = effectiveDockHeight();
      dragDockHeight_ = resizeStartDockHeight_;
      pressedKey_ = "__sep__";
      dockHost_.requestRedraw();
      return;
    }
    if (hit && hit->kind == LayoutSlot::Kind::Search) {
      searchPressed_ = (button == ltk::kMouseLeft);
      pressedKey_ = "__search__";
      dockHost_.requestRedraw();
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
      if (button == ltk::kMouseLeft) {
        st.iconY.animateTo(0.0, 65.0, EasingType::OutQuad, now);
        st.iconScale.animateTo(0.82, 65.0, EasingType::OutQuad, now);
        st.popPhase = 0;
      }
      dockHost_.requestRedraw();
    }
    return;
  }

  pointerDown_ = false;
  pinPressed_ = false;
  searchPressed_ = false;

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
    dockHost_.requestRedraw();
    return;
  }

  if (isDraggingApp_) {
    isDraggingApp_ = false;
    setDesiredCursor(ltk::wayland::CursorKind::Default);
    bool canRemove = taskbar_.isPinned(draggingAppId_);
    if (dragOutsideDock_ && canRemove) {
      std::string removeId = draggingAppId_;
      dragFloatingActive_ = false;
      dragPoofActive_ = true;
      poofScale_.animateFromTo(0.96, 0.25, 160.0, EasingType::InBack, now);
      poofOpacity_.animateFromTo(0.92, 0.0, 150.0, EasingType::InQuad, now);
      taskbar_.unpinApp(removeId, now);
      draggingAppId_.clear();
      dragOutsideIconName_.clear();
      dragSourceIndex_ = -1;
      dragTargetIndex_ = -1;
      dragOutsideDock_ = false;
      appsExtraWidthAnim_.setImmediate(0.0);
      for (auto &kv : animStates_)
        kv.second.shiftX.setImmediate(0.0);
      rebuildModelFromToplevels(now);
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
    syncAppsExtraWidth(now);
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
                             SpringSpec::PixelFast(), now);
    dragSnapY_.animateFromTo(dragOverlayY_,
                             dockOriginScreenY + tBgY + tBgH * 0.5,
                             SpringSpec::PixelFast(), now);
    if (wasOutside)
      onModelUpdated(now);
    updateDragOverlaySurface();
    dockHost_.requestRedraw();
    return;
  }

  dragOutsideIconName_.clear();
  for (auto &kv : animStates_) {
    if (kv.second.rippleOpacity.value() > 0.01)
      fadeRipple(kv.second, now);
  }

  if (!hit) {
    dockHost_.requestRedraw();
    return;
  }

  if (hit->kind == LayoutSlot::Kind::Pin && button == ltk::kMouseLeft &&
      pressedKey_ == "__pin__") {
    pinned_ = !pinned_;
    updateInputRegionAndExclusiveZone();
    dockHost_.requestRedraw();
    return;
  }
  if (hit->kind == LayoutSlot::Kind::Search) {
    if (button == ltk::kMouseRight) {
      openContextMenuForSlot(*hit, now);
    } else if (button == ltk::kMouseLeft) {
      folderPopup_.close(now);
      DesktopEntries::execDetached(
          {"qs", "-c", "ii", "ipc", "call", "search", "toggle"});
    }
    dockHost_.requestRedraw();
    return;
  }
  if (hit->kind == LayoutSlot::Kind::Apps ||
      (hit->kind == LayoutSlot::Kind::AppEntry &&
       hit->entry.appId != "SEPARATOR")) {
    bool isApps = (hit->kind == LayoutSlot::Kind::Apps);
    std::string key = isApps ? "__apps__" : hit->entry.appId;
    auto &st = animForKey(key, hit->dockEntryIndex, now);

    if (button == ltk::kMouseRight) {
      st.iconY.setImmediate(0.0);
      st.iconScale.setImmediate(1.0);
      openContextMenuForSlot(*hit, now);
      return;
    }
    if (button == ltk::kMouseMiddle) {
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
    if (button == ltk::kMouseLeft) {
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
        folderPopup_.openForFolder(
            dockSurface_.zwlrLayerSurface(),
            static_cast<int>(std::round(s.rect.x + s.rect.w * 0.5)),
            static_cast<int>(std::round(bgY)), entry.appId, nowMs);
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
      toplevels_.activate(entry.toplevels[anim.lastFocused]->id);
    }
    return;
  }

  const auto &tl = entry.toplevels[0];
  if (tl->activated)
    toplevels_.setMinimized(tl->id, true);
  else
    toplevels_.activate(tl->id);
}

void DockWindow::triggerButtonAnim(ButtonAnimState &anim, bool isRunning,
                                   uint64_t nowMs) {
  if (isRunning) {
    anim.iconY.animateTo(-2.0, 90.0, EasingType::OutCubic, nowMs);
    anim.iconScale.animateTo(1.0, 90.0, EasingType::OutCubic, nowMs);
  } else {
    anim.iconY.setImmediate(0.0);
    anim.iconScale.animateTo(1.0, 70.0, EasingType::OutCubic, nowMs);
  }
  anim.popPhase = 1;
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
  std::vector<LayoutSlot> slots;
  double bgX, bgW, bgY, bgH, appsX, appsW;
  computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);
  int ax = static_cast<int>(std::round(slot.rect.x + slot.rect.w * 0.5));
  int ay = static_cast<int>(std::round(bgY));

  ContextTargetKind kind = ContextTargetKind::App;
  if (slot.kind == LayoutSlot::Kind::Apps)
    kind = ContextTargetKind::Apps;
  else if (slot.kind == LayoutSlot::Kind::Search)
    kind = ContextTargetKind::Search;
  else if (TaskbarApps::isFolder(slot.entry.appId))
    kind = ContextTargetKind::Folder;

  contextMenu_.open(dockSurface_.zwlrLayerSurface(), ax, ay, kind, slot.entry,
                    nowMs);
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
  uint64_t now = lcore::steadyNowMs();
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
    folderPlaceholderOpacity_.animateTo(1.0, SpringSpec::fastEffects(), now);
    dndActivateDueMs_ = 0;
    onModelUpdated(now);
  } else {
    externalFolderDragActive_ = false;
    handleDndMotion(x, y);
  }
  dockHost_.requestRedraw();
}

void DockWindow::handleDndMotion(double x, double y) {
  uint64_t now = lcore::steadyNowMs();
  std::vector<LayoutSlot> slots;
  double bgX, bgW, bgY, bgH, appsX, appsW;
  computeSlots(slots, bgX, bgW, bgY, bgH, appsX, appsW);

  if (externalFolderDragActive_) {
    int nextIdx = findExternalInsertIndex(x - appsX);
    if (nextIdx != externalFolderInsertIndex_) {
      externalFolderInsertIndex_ = nextIdx;
      folderPlaceholderX_.animateTo(static_cast<double>(nextIdx),
                                    SpringSpec::PixelFast(), now);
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
    dndActivateDueMs_ = hitSlot ? (now + 300) : 0;
  }
}

void DockWindow::handleDndLeave() {
  uint64_t now = lcore::steadyNowMs();
  dndHoveringDock_ = false;
  dndActivateDueMs_ = 0;
  dndActivateSlotIdx_ = -999;
  externalFolderDragActive_ = false;
  externalFolderCandidatePath_.clear();
  externalFolderInsertIndex_ = -1;
  folderPlaceholderOpacity_.animateTo(0.0, SpringSpec::fastEffects(), now);
  onModelUpdated(now);
  dockHost_.requestRedraw();
}

void DockWindow::handleDndDrop(double x, double y,
                               const std::vector<std::string> &uris) {
  uint64_t now = lcore::steadyNowMs();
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
      rebuildModelFromToplevels(now);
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
        rebuildModelFromToplevels(now);
      }
      return;
    }
    if (s.kind == LayoutSlot::Kind::AppEntry && s.entry.appId != "SEPARATOR") {
      if (TaskbarApps::isFolder(s.entry.appId)) {
        std::string fPath = TaskbarApps::folderPathForId(s.entry.appId);
        for (const auto &u : uris) {
          std::string p = decodeFileUri(u);
          if (!p.empty() && p != fPath)
            DesktopEntries::execDetached({"gio", "copy", p, fPath});
        }
        return;
      }
      if (!s.entry.toplevels.empty()) {
        toplevels_.activate(s.entry.toplevels[0]->id);
      } else if (auto de = desktop_.heuristicLookup(s.entry.appId)) {
        DesktopEntries::executeCommand(de->exec, de->path, de->icon, de->name,
                                       de->desktopPath);
      }
      return;
    }
  }

  std::string p = extractSingleLocalPath(uris);
  std::error_code ec;
  if (!p.empty() && fs::exists(p, ec) && fs::is_directory(p, ec)) {
    taskbar_.pinFolder(p, -1, now);
    rebuildModelFromToplevels(now);
  }
}

} // namespace ldock::ui

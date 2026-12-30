#include "ui/PreviewPopup.hpp"

#include <logical-core/Time.hpp>

#include <algorithm>
#include <cmath>

namespace ldock::ui {

PreviewPopup::PreviewPopup(ltk::wayland::AppLoop &wl,
                           ltk::wayland::ForeignToplevelManager &toplevels,
                           ConfigManager &cfg, IconTheme &icons,
                           DesktopEntries &desktop)
    : wl_(wl), toplevels_(toplevels), cfg_(cfg), icons_(icons),
      desktop_(desktop), surface_(wl), host_(wl, surface_, cfg.theme()) {
  host_.setBuild([this](ltk::UiContext &ui) { buildUi(ui); });
  auto hostEnter = surface_.onPointerEnter;
  surface_.onPointerEnter = [this, hostEnter = std::move(hostEnter)](double x,
                                                                      double y) {
    pointerInside_ = true;
    if (show_ || visible_) {
      shouldShow_ = true;
      timerPending_ = false;
    }
    if (hostEnter)
      hostEnter(x, y);
  };
  host_.onBeforePointerMotion = [this](double, double) {
    pointerInside_ = true;
    if (show_ || visible_) {
      shouldShow_ = true;
      timerPending_ = false;
    }
    return false;
  };
  host_.onBeforePointerLeave = [this]() {
    pointerInside_ = false;
    scheduleHide(lcore::steadyNowMs());
  };
  host_.onBeforePointerButton = [this](const ltk::wayland::PointerButtonEvent &ev) {
    if (!ev.pressed && ev.button == ltk::kMouseMiddle) {
      for (const auto &c : lastCards_) {
        ltk::Rect r{};
        if (c.nodeId != 0 && host_.ui().findNodeRect(c.nodeId, r) &&
            r.contains(ev.x, ev.y)) {
          toplevels_.close(c.toplevelId);
          return true;
        }
      }
    }
    return false;
  };

  surface_.dnd.onEnter = [this](double x, double y,
                                const std::vector<std::string> &) {
    handleDndEnter(x, y);
    return std::string();
  };
  surface_.dnd.onMotion = [this](double x, double y) { handleDndMotion(x, y); };
}

PreviewPopup::~PreviewPopup() { closeSurface(); }

void PreviewPopup::pruneUnusedCaptures() {
  std::vector<uint64_t> keepIds;
  keepIds.reserve(entry_.toplevels.size());
  for (const auto &tl : entry_.toplevels) {
    if (tl)
      keepIds.push_back(tl->id);
  }
  toplevels_.pruneCaptures(keepIds);
  for (auto it = captureCache_.begin(); it != captureCache_.end();) {
    if (std::find(keepIds.begin(), keepIds.end(), it->first) == keepIds.end())
      it = captureCache_.erase(it);
    else
      ++it;
  }
}

ltk::Image PreviewPopup::syncCaptureImage(uint64_t toplevelId) {
  const auto *frame = toplevels_.getCapture(toplevelId);
  if (!frame || frame->width <= 0 || frame->height <= 0 ||
      frame->argb32Premul.empty()) {
    return {};
  }
  if (auto it = captureCache_.find(toplevelId); it != captureCache_.end()) {
    if (it->second.first == frame->generation)
      return it->second.second;
  }
  ltk::Image img = ltk::Image::fromArgb32Premul(
      reinterpret_cast<const uint8_t *>(frame->argb32Premul.data()),
      frame->width, frame->height, frame->width * 4);
  captureCache_[toplevelId] = {frame->generation, img};
  return img;
}

void PreviewPopup::scheduleShow(wl_output *output, double anchorCenterX,
                                double dockActiveSurfaceHeight,
                                const TaskbarAppEntry &entry, bool fastDrag,
                                uint64_t nowMs) {
  if (entry.toplevels.empty()) {
    scheduleHide(nowMs);
    return;
  }
  bool sameApp = (entry_.appId == entry.appId);
  bool sameToplevels = (entry_.toplevels.size() == entry.toplevels.size());
  if (sameToplevels) {
    for (size_t i = 0; i < entry.toplevels.size(); ++i) {
      uint64_t a = entry_.toplevels[i] ? entry_.toplevels[i]->id : 0;
      uint64_t b = entry.toplevels[i] ? entry.toplevels[i]->id : 0;
      if (a != b) {
        sameToplevels = false;
        break;
      }
    }
  }
  bool geoChanged = (output_ != output) ||
                    (std::abs(anchorCenterX_ - anchorCenterX) > 0.5) ||
                    (std::abs(dockSurfaceHeight_ - dockActiveSurfaceHeight) >
                     0.5) ||
                    !sameToplevels;
  output_ = output;
  anchorCenterX_ = anchorCenterX;
  dockSurfaceHeight_ = dockActiveSurfaceHeight;
  entry_ = entry;
  shouldShow_ = true;
  host_.setTheme(cfg_.theme());

  if (!sameApp)
    pruneUnusedCaptures();

  if ((show_ || host_.isPopupClosing()) && sameApp) {
    show_ = true;
    timerPending_ = false;
    if (!host_.isPopupClosing() && !geoChanged && surface_.isCreated())
      return;
    openSurface(nowMs, host_.isPopupClosing());
    host_.requestRedraw();
    return;
  }

  uint64_t interval = fastDrag ? 150 : (show_ ? 80 : 1000);
  timerDueMs_ = nowMs + interval;
  timerPending_ = true;

  if (show_) {
    openSurface(nowMs, false);
    host_.requestRedraw();
  }
}

void PreviewPopup::scheduleHide(uint64_t nowMs) {
  if (pointerInside_)
    return;
  if (!show_ && !visible_) {
    shouldShow_ = false;
    timerPending_ = false;
    return;
  }
  if (!shouldShow_ && timerPending_)
    return;
  shouldShow_ = false;
  timerDueMs_ = nowMs + 250;
  timerPending_ = true;
}

void PreviewPopup::hideImmediate() {
  shouldShow_ = false;
  show_ = false;
  timerPending_ = false;
  pointerInside_ = false;
  host_.resetPopupAnimation();
  closeSurface();
}

void PreviewPopup::updateAnchorAndEntry(double anchorCenterX,
                                        double dockActiveSurfaceHeight,
                                        const TaskbarAppEntry &entry) {
  anchorCenterX_ = anchorCenterX;
  dockSurfaceHeight_ = dockActiveSurfaceHeight;
  entry_ = entry;
  if (entry_.toplevels.empty()) {
    hideImmediate();
    return;
  }
  pruneUnusedCaptures();
  if (show_) {
    openSurface(lcore::steadyNowMs(), false);
    host_.requestRedraw();
  }
}

void PreviewPopup::onToplevelTitleChanged(uint64_t toplevelId,
                                          const std::string &newTitle) {
  if (!visible_ && !show_)
    return;
  for (auto &tl : entry_.toplevels) {
    if (tl && tl->id == toplevelId) {
      tl->title = newTitle;
      if (surface_.isCreated())
        host_.requestRedraw();
      break;
    }
  }
}

void PreviewPopup::onCaptureReady(uint64_t toplevelId) {
  if (!visible_ && !show_)
    return;
  for (const auto &tl : entry_.toplevels) {
    if (tl && tl->id == toplevelId) {
      if (!surface_.isCreated()) {
        openSurface(lcore::steadyNowMs(), false);
        if (surface_.isCreated())
          host_.requestRedraw();
        break;
      }
      double bgW = 0.0, bgH = 0.0;
      computeLayout(lastCards_, bgW, bgH);
      const double elev = DockMetrics::kElevationMargin;
      const double extraX = ltk::SurfaceHost::popupOvershootMargin(bgW);
      const double extraY = ltk::SurfaceHost::popupOvershootMargin(bgH);
      int surfW = static_cast<int>(std::ceil(bgW + (elev + extraX) * 2.0));
      int surfH = static_cast<int>(std::ceil(bgH + elev * 2.0 + extraY));
      auto *outInfo = wl_.findOutputByWl(output_);
      int scrW = outInfo ? outInfo->width : 1920;
      int leftMargin = static_cast<int>(std::round(anchorCenterX_ - surfW * 0.5));
      leftMargin = std::clamp(leftMargin, 4, std::max(4, scrW - surfW - 4));
      int bottomMargin =
          static_cast<int>(std::round(dockSurfaceHeight_ + 8.0 - elev));
      bool layoutChanged = (surfW != lastSurfW_ || surfH != lastSurfH_ ||
                            leftMargin != lastLeftMargin_ ||
                            bottomMargin != lastBottomMargin_ ||
                            std::abs(bgW - lastLayoutBgW_) > 0.5 ||
                            std::abs(bgH - lastLayoutBgH_) > 0.5);
      if (layoutChanged)
        openSurface(lcore::steadyNowMs(), false);
      host_.invalidatePopupSnapshot();
      host_.requestRedraw();
      break;
    }
  }
}

void PreviewPopup::computeLayout(std::vector<CardInfo> &outCards,
                                 double &outBgW, double &outBgH) {
  outCards.clear();
  constexpr double kSpacing = 6.0;
  double maxThumbH = 0.0;
  double totalInnerW = 0.0;

  for (const auto &tl : entry_.toplevels) {
    if (!tl)
      continue;
    ltk::Image cap = syncCaptureImage(tl->id);
    double srcW = 16.0, srcH = 10.0;
    if (cap) {
      srcW = std::max(1, cap.width());
      srcH = std::max(1, cap.height());
    }
    double scale = std::min(kMaxPreviewW / srcW, kMaxPreviewH / srcH);
    double tw = std::clamp(std::round(srcW * scale), 140.0, kMaxPreviewW);
    double th = std::clamp(std::round(srcH * scale), 80.0, kMaxPreviewH);
    maxThumbH = std::max(maxThumbH, th);

    CardInfo ci;
    ci.toplevelId = tl->id;
    ci.title = tl->title;
    ci.thumbW = tw;
    ci.thumbH = th;
    ci.capture = std::move(cap);
    outCards.push_back(std::move(ci));
  }

  if (outCards.empty()) {
    outBgW = 100.0;
    outBgH = 80.0;
    return;
  }

  for (size_t i = 0; i < outCards.size(); ++i) {
    totalInnerW += outCards[i].thumbW;
    if (i + 1 < outCards.size())
      totalInnerW += kSpacing;
  }
  outBgW = totalInnerW + kCardPad * 2.0;
  outBgH = kControlsH + maxThumbH + kCardPad * 2.0;
}

void PreviewPopup::buildUi(ltk::UiContext &ui) {
  if (!visible_ && !show_ && !host_.isPopupClosing())
    return;

  const auto &theme = ui.theme();
  const double elev = DockMetrics::kElevationMargin;
  double bgW = 0.0, bgH = 0.0;
  computeLayout(lastCards_, bgW, bgH);

  double maxThumbH = std::max(80.0, bgH - kControlsH - kCardPad * 2.0);
  double drawBgW = std::max(40.0, animBgW_.value() > 1.0 ? animBgW_.value() : bgW);
  double drawBgH = std::max(40.0, animBgH_.value() > 1.0 ? animBgH_.value() : bgH);

  std::string fallbackIconName =
      desktop_.guessIcon(entry_.appId, [this](const std::string &n) {
        return icons_.iconExists(n);
      });
  ltk::Image fallbackIcon = icons_.getIcon(fallbackIconName, 48);

  ui.box({.width = ltk::SizeSpec::Fill(),
          .height = ltk::SizeSpec::Fill(),
          .padding = ltk::Insets::all(elev),
          .align = ltk::Align::Center,
          .justify = ltk::Justify::End},
         [&]() {
           ui.row({.id = "preview_card",
                   .width = ltk::SizeSpec::Fixed(drawBgW),
                   .height = ltk::SizeSpec::Fixed(drawBgH),
                   .padding = ltk::Insets::all(kCardPad),
                   .gap = 6.0,
                   .align = ltk::Align::Center,
                   .justify = ltk::Justify::Center,
                   .radius = ltk::CornerRadii::all(theme.radiusMd),
                   .bg = theme.surfaceContainer,
                   .border = {1.0, theme.layer0Border},
                   .shadow = {7.0, 2.0, theme.shadowSoft},
                   .opacity = 1.0,
                   .clip = true},
                  [&]() {
                    for (auto &c : lastCards_) {
                      auto scope = ui.idScope(c.toplevelId);
                      bool &hov = ui.state<bool>("hov", false);
                      Color cardBg = ui.animateColor(
                          "bg",
                          hov ? Color::transparentize(theme.onLayer0, 0.93)
                              : Color::transparent());
                      uint64_t tid = c.toplevelId;
                      ltk::InteractOpts interact;
                      interact.enabled = true;
                      interact.onHover = [&hov](bool h) { hov = h; };
                      interact.onClick = [this, tid]() {
                        toplevels_.activate(tid);
                        hideImmediate();
                      };

                      auto cr = ui.column(
                          {.id = "win_card",
                           .width = ltk::SizeSpec::Fixed(c.thumbW),
                           .height = ltk::SizeSpec::Fixed(kControlsH + maxThumbH),
                           .radius = ltk::CornerRadii::all(theme.radiusSm),
                           .bg = cardBg,
                           .interact = std::move(interact)},
                          [&]() {
                            ui.row({.width = ltk::SizeSpec::Fill(),
                                    .height = ltk::SizeSpec::Fixed(kControlsH),
                                    .padding = ltk::Insets::trbl(0.0, 2.0, 0.0, 6.0),
                                    .gap = 4.0,
                                    .align = ltk::Align::Center},
                                   [&]() {
                                     ui.text(c.title,
                                             {.sizePx = theme.fontSmall,
                                              .weight = 450,
                                              .family = theme.fontMain,
                                              .color = theme.onSurface,
                                              .ellipsize = true},
                                             ltk::SizeSpec::Weight(1.0));
                                     auto closeResp = ui.iconButton(
                                         {.id = "close_btn",
                                          .icon = "close",
                                          .variant =
                                              ltk::IconButtonVariant::Standard,
                                          .size = 26.0,
                                          .iconSize = theme.fontNormal});
                                     if (closeResp.clicked)
                                       toplevels_.close(tid);
                                   });

                            ui.box({.width = ltk::SizeSpec::Fill(),
                                    .height = ltk::SizeSpec::Fixed(maxThumbH),
                                    .align = ltk::Align::Center,
                                    .justify = ltk::Justify::Center,
                                    .radius =
                                        ltk::CornerRadii::all(theme.radiusSm),
                                    .bg = c.capture ? Color::transparent()
                                                    : theme.layer1,
                                    .clip = true},
                                   [&]() {
                                     if (c.capture) {
                                       ui.image(
                                           c.capture,
                                           ltk::SizeSpec::Fixed(c.thumbW),
                                           ltk::SizeSpec::Fixed(c.thumbH),
                                           ltk::ImageFit::Contain,
                                           ltk::CornerRadii::all(
                                               theme.radiusSm));
                                     } else if (fallbackIcon) {
                                       ui.image(fallbackIcon, 48.0, 48.0,
                                                ltk::ImageFit::Contain);
                                     }
                                   });
                          });
                      c.nodeId = cr.id;
                    }
                  });
         });
}

void PreviewPopup::openSurface(uint64_t nowMs, bool triggerPivot) {
  if (entry_.toplevels.empty())
    return;
  double bgW = 0.0, bgH = 0.0;
  computeLayout(lastCards_, bgW, bgH);

  const double elev = DockMetrics::kElevationMargin;
  const double extraX = ltk::SurfaceHost::popupOvershootMargin(bgW);
  const double extraY = ltk::SurfaceHost::popupOvershootMargin(bgH);
  int surfW = static_cast<int>(std::ceil(bgW + (elev + extraX) * 2.0));
  int surfH = static_cast<int>(std::ceil(bgH + elev * 2.0 + extraY));

  auto *outInfo = wl_.findOutputByWl(output_);
  int scrW = outInfo ? outInfo->width : 1920;
  int leftMargin = static_cast<int>(std::round(anchorCenterX_ - surfW * 0.5));
  leftMargin = std::clamp(leftMargin, 4, std::max(4, scrW - surfW - 4));
  int bottomMargin =
      static_cast<int>(std::round(dockSurfaceHeight_ + 8.0 - elev));

  bool wasCreated = surface_.isCreated();
  if (!wasCreated) {
    ltk::wayland::LayerSurfaceConfig lcfg;
    lcfg.output = output_;
    lcfg.layer = ltk::wayland::Layer::Overlay;
    lcfg.anchor =
        ltk::wayland::Anchor::Bottom | ltk::wayland::Anchor::Left;
    lcfg.width = surfW;
    lcfg.height = surfH;
    lcfg.ns = "logical-dock:preview";
    lcfg.keyboard = ltk::wayland::KeyboardInteractivity::None;
    lcfg.exclusiveZone = -1;
    lcfg.marginBottom = bottomMargin;
    lcfg.marginLeft = leftMargin;
    surface_.create(lcfg);
    animBgW_.setImmediate(bgW);
    animBgH_.setImmediate(bgH);
    surface_.setInputRect(0, 0, surfW, surfH);
  } else {
    bool surfaceChanged = false;
    if (surfW != lastSurfW_ || surfH != lastSurfH_) {
      surface_.setSize(surfW, surfH);
      surfaceChanged = true;
    }
    if (leftMargin != lastLeftMargin_ || bottomMargin != lastBottomMargin_) {
      surface_.setMargins(0, 0, bottomMargin, leftMargin);
      surfaceChanged = true;
    }
    animBgW_.animateTo(bgW, SpringSpec::PixelFast(), nowMs);
    animBgH_.animateTo(bgH, SpringSpec::PixelFast(), nowMs);
    if (surface_.setInputRect(0, 0, surfW, surfH))
      surfaceChanged = true;
    if (surfaceChanged)
      surface_.commit();
  }
  lastSurfW_ = surfW;
  lastSurfH_ = surfH;
  lastLeftMargin_ = leftMargin;
  lastBottomMargin_ = bottomMargin;
  lastLayoutBgW_ = bgW;
  lastLayoutBgH_ = bgH;

  if (triggerPivot || host_.isPopupClosing()) {
    const double padX = elev + extraX;
    double pivotX =
        std::clamp(anchorCenterX_ - lastLeftMargin_, padX + 12.0,
                   std::max(padX + 12.0, surfW - padX - 12.0));
    host_.openFromPivot({pivotX, surfH - elev});
  }
  visible_ = true;
}

void PreviewPopup::closeSurface() {
  if (surface_.isCreated())
    surface_.destroy();
  for (const auto &c : lastCards_)
    toplevels_.releaseCapture(c.toplevelId);
  captureCache_.clear();
  lastCards_.clear();
  visible_ = false;
  lastSurfW_ = 0;
  lastSurfH_ = 0;
  lastLeftMargin_ = INT_MIN;
  lastBottomMargin_ = INT_MIN;
  lastLayoutBgW_ = 0.0;
  lastLayoutBgH_ = 0.0;
  if (onVisibilityChanged)
    onVisibilityChanged();
}

void PreviewPopup::tick(uint64_t nowMs) {
  if (pointerInside_ && (show_ || visible_)) {
    shouldShow_ = true;
    timerPending_ = false;
  }
  if (timerPending_ && nowMs >= timerDueMs_) {
    timerPending_ = false;
    bool nextShow = shouldShow_ && !entry_.toplevels.empty();
    if (nextShow != show_) {
      show_ = nextShow;
      if (show_) {
        openSurface(nowMs, true);
        if (toplevels_.canCapture()) {
          for (const auto &tl : entry_.toplevels) {
            if (tl)
              toplevels_.requestCapture(tl->id, nowMs);
          }
        }
        if (onVisibilityChanged)
          onVisibilityChanged();
      } else {
        if (surface_.clearInputRegion())
          surface_.commit();
        if (!surface_.isConfigured() || ltk::snapAnimations()) {
          closeSurface();
        } else {
          if (onVisibilityChanged)
            onVisibilityChanged();
          host_.closeToPivot([this]() { closeSurface(); });
        }
      }
    }
  }

  if (!visible_ && !show_)
    return;

  const double nowF = lcore::steadyNowMsF();
  bool animating = animBgW_.update(nowF);
  animating |= animBgH_.update(nowF);

  if (show_ && toplevels_.canCapture()) {
    for (const auto &tl : entry_.toplevels) {
      if (tl)
        toplevels_.requestCapture(tl->id, nowMs);
    }
  }

  if (animating && surface_.isCreated())
    host_.requestRedraw();
}

uint64_t PreviewPopup::nextWakeupMs(uint64_t nowMs) const {
  uint64_t waitMs = UINT64_MAX;
  if ((visible_ || show_) && (animBgW_.running() || animBgH_.running()) &&
      surface_.isConfigured() && !surface_.isFramePending()) {
    waitMs = 16;
  }
  if (timerPending_)
    waitMs = std::min(waitMs, timerDueMs_ <= nowMs ? 0 : (timerDueMs_ - nowMs));
  if (show_ && surface_.isConfigured() && toplevels_.canCapture())
    waitMs = std::min<uint64_t>(waitMs, 125);
  return waitMs;
}

void PreviewPopup::handleDndEnter(double x, double y) {
  if (show_ || visible_) {
    shouldShow_ = true;
    timerPending_ = false;
  }
  handleDndMotion(x, y);
}

void PreviewPopup::handleDndMotion(double x, double y) {
  for (const auto &c : lastCards_) {
    ltk::Rect r{};
    if (c.nodeId != 0 && host_.ui().findNodeRect(c.nodeId, r) &&
        r.contains(x, y)) {
      toplevels_.activate(c.toplevelId);
      break;
    }
  }
}

} // namespace ldock::ui

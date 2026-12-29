#include "ui/PreviewPopup.hpp"
#include "ui/CairoHelpers.hpp"
#include "wayland/WlrLayerShellProtocol.hpp"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <malloc.h>

namespace ldock::ui {

PreviewPopup::PreviewPopup(WaylandApp &wl, ConfigManager &cfg, IconTheme &icons,
                           DesktopEntries &desktop)
    : wl_(wl), cfg_(cfg), icons_(icons), desktop_(desktop), surface_(wl) {
  surface_.onRender = [this](cairo_t *cr, int w, int h) { render(cr, w, h); };
  surface_.onPointerEnter = [this](double x, double y) {
    pointerInside_ = true;
    if (show_ || visible_) {
      shouldShow_ = true;
      timerPending_ = false;
    }
    handleMotion(x, y);
  };
  surface_.onPointerLeave = [this]() {
    pointerInside_ = false;
    hoveredCard_ = -1;
    hoveredClose_ = -1;
    wl_.setCursor(CursorKind::Default);
    scheduleHide(WaylandApp::nowMs());
    surface_.requestFrame();
  };
  surface_.onPointerMotion = [this](double x, double y, uint32_t) {
    handleMotion(x, y);
  };
  surface_.onPointerButton = [this](uint32_t btn, bool pressed, double x,
                                    double y, uint32_t) {
    handleButton(btn, pressed, x, y);
  };
  surface_.onDndEnter = [this](double x, double y,
                               const std::vector<std::string> &) {
    handleDndEnter(x, y);
  };
  surface_.onDndMotion = [this](double x, double y) { handleDndMotion(x, y); };
}

PreviewPopup::~PreviewPopup() { closeSurface(); }

void PreviewPopup::pruneUnusedCaptures() {
  std::vector<uint64_t> keepIds;
  keepIds.reserve(entry_.toplevels.size());
  for (const auto &tl : entry_.toplevels) {
    if (tl)
      keepIds.push_back(tl->id);
  }
  wl_.pruneWindowCaptures(keepIds);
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
  output_ = output;
  anchorCenterX_ = anchorCenterX;
  dockSurfaceHeight_ = dockActiveSurfaceHeight;
  entry_ = entry;
  shouldShow_ = true;

  if (!sameApp) {
    pruneUnusedCaptures();
  }

  if (show_ && sameApp) {
    timerPending_ = false;
    openSurface(nowMs);
    surface_.requestFrame();
    return;
  }

  uint64_t interval = fastDrag ? 150 : (show_ ? 80 : 1000);
  timerDueMs_ = nowMs + interval;
  timerPending_ = true;

  if (show_) {
    openSurface(nowMs);
    surface_.requestFrame();
  }
}

void PreviewPopup::scheduleHide(uint64_t nowMs) {
  if (pointerInside_)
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
  openOpacity_.setImmediate(0.0);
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
    openSurface(WaylandApp::nowMs());
    surface_.requestFrame();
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
        surface_.requestFrame();
      break;
    }
  }
}

void PreviewPopup::computeLayout(std::vector<CardLayout> &outCards,
                                 double &outBgW, double &outBgH) const {
  outCards.clear();
  const auto &theme = cfg_.theme();
  double spacing = 6.0;
  double x = theme.elevationMargin + kCardPad;
  double topPad = theme.elevationMargin + kCardPad;

  struct RawCard {
    double w;
    double thumbW;
    double thumbH;
    uint64_t id;
    std::string title;
  };
  std::vector<RawCard> raws;
  raws.reserve(entry_.toplevels.size());
  double maxThumbH = 0.0;

  for (const auto &tl : entry_.toplevels) {
    if (!tl)
      continue;
    cairo_surface_t *cap = wl_.getWindowCaptureSurface(tl->id);
    double srcW = 16.0, srcH = 10.0;
    if (cap) {
      int cw = cairo_image_surface_get_width(cap);
      int ch = cairo_image_surface_get_height(cap);
      if (cw > 0 && ch > 0) {
        srcW = cw;
        srcH = ch;
      }
    }
    double scale = std::min(kMaxPreviewW / srcW, kMaxPreviewH / srcH);
    double tw = std::max(140.0, std::round(srcW * scale));
    double th = std::max(80.0, std::round(srcH * scale));
    tw = std::min(tw, kMaxPreviewW);
    th = std::min(th, kMaxPreviewH);
    maxThumbH = std::max(maxThumbH, th);
    raws.push_back({tw, tw, th, tl->id, tl->title});
  }

  if (raws.empty()) {
    outBgW = 100.0;
    outBgH = 80.0;
    return;
  }

  outCards.reserve(raws.size());
  double totalInnerW = 0.0;
  for (size_t i = 0; i < raws.size(); ++i) {
    const auto &r = raws[i];
    CardLayout cl;
    cl.toplevelId = r.id;
    cl.title = r.title;
    cl.cardRect = {x, topPad, r.w, kControlsH + maxThumbH};
    cl.closeRect = {x + r.w - kControlsH, topPad, kControlsH, kControlsH};
    double thumbOffY = topPad + kControlsH + (maxThumbH - r.thumbH) * 0.5;
    cl.thumbRect = {x, thumbOffY, r.thumbW, r.thumbH};
    outCards.push_back(std::move(cl));
    x += r.w + (i + 1 < raws.size() ? spacing : 0.0);
    totalInnerW += r.w + (i + 1 < raws.size() ? spacing : 0.0);
  }

  outBgW = totalInnerW + kCardPad * 2.0;
  outBgH = kControlsH + maxThumbH + kCardPad * 2.0;
}

void PreviewPopup::openSurface(uint64_t nowMs) {
  if (entry_.toplevels.empty())
    return;
  std::vector<CardLayout> cards;
  double bgW = 0.0, bgH = 0.0;
  computeLayout(cards, bgW, bgH);

  const auto &theme = cfg_.theme();
  int surfW = static_cast<int>(std::ceil(bgW + theme.elevationMargin * 2.0));
  int surfH = static_cast<int>(std::ceil(bgH + theme.elevationMargin * 2.0));

  OutputInfo *outInfo = wl_.findOutputByWl(output_);
  int scrW = outInfo ? outInfo->width : 1920;
  int leftMargin = static_cast<int>(std::round(anchorCenterX_ - surfW * 0.5));
  leftMargin = std::clamp(leftMargin, 4, std::max(4, scrW - surfW - 4));
  int bottomMargin = static_cast<int>(
      std::round(dockSurfaceHeight_ + 8.0 - theme.elevationMargin));

  bool wasCreated = surface_.isCreated();
  if (!wasCreated) {
    uint32_t anchor =
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    surface_.create(output_, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, anchor, surfW,
                    surfH, "logical-dock:preview", 0);
    surface_.setExclusiveZone(-1);
    animBgW_.setImmediate(bgW);
    animBgH_.setImmediate(bgH);
  } else if (surface_.width() != surfW || surface_.height() != surfH) {
    surface_.setSize(surfW, surfH);
  }
  surface_.setMargins(0, 0, bottomMargin, leftMargin);
  surface_.setInputRect(0, 0, surfW, surfH);
  surface_.commitState();

  animBgW_.animateTo(bgW, 200.0, EasingType::ExpressiveEffects, nowMs);
  animBgH_.animateTo(bgH, 200.0, EasingType::ExpressiveEffects, nowMs);
  visible_ = true;
}

void PreviewPopup::closeSurface() {
  bool wasCreated = surface_.isCreated();
  if (wasCreated) {
    surface_.destroy();
  }
  wl_.releaseAllWindowCaptures();
  if (wasCreated)
    malloc_trim(0);
  visible_ = false;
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
      openOpacity_.animateTo(show_ ? 1.0 : 0.0, 200.0,
                             EasingType::ExpressiveEffects, nowMs);
      if (show_) {
        openSurface(nowMs);
        for (const auto &tl : entry_.toplevels) {
          if (tl)
            wl_.requestWindowCapture(tl->id, nowMs);
        }
      }
      if (onVisibilityChanged)
        onVisibilityChanged();
    }
  }

  if (!visible_ && !show_)
    return;

  bool animating = openOpacity_.update(nowMs);
  animating |= animBgW_.update(nowMs);
  animating |= animBgH_.update(nowMs);

  if (show_) {
    for (const auto &tl : entry_.toplevels) {
      if (tl)
        wl_.requestWindowCapture(tl->id, nowMs);
    }
  }

  if (!show_ && openOpacity_.value() <= 0.005) {
    closeSurface();
    return;
  }

  if (animating && surface_.isCreated()) {
    surface_.requestFrame();
  }
}

uint64_t PreviewPopup::nextWakeupMs(uint64_t nowMs) const {
  uint64_t waitMs = UINT64_MAX;
  if ((visible_ || show_) &&
      (openOpacity_.running() || animBgW_.running() || animBgH_.running())) {
    return 16;
  }
  if (timerPending_) {
    waitMs = std::min(waitMs, timerDueMs_ <= nowMs ? 0 : (timerDueMs_ - nowMs));
  }
  if (show_) {
    waitMs = std::min<uint64_t>(waitMs, 125);
  }
  return waitMs;
}

void PreviewPopup::render(cairo_t *cr, int w, int h) {
  double op = openOpacity_.value();
  if (op <= 0.005)
    return;

  const auto &theme = cfg_.theme();
  std::vector<CardLayout> cards;
  double bgW = 0.0, bgH = 0.0;
  computeLayout(cards, bgW, bgH);

  double drawBgW =
      std::max(40.0, animBgW_.value() > 1.0 ? animBgW_.value() : bgW);
  double drawBgH =
      std::max(40.0, animBgH_.value() > 1.0 ? animBgH_.value() : bgH);
  double bgX = (w - drawBgW) * 0.5;
  double bgY = h - theme.elevationMargin - drawBgH;

  bool useGroup = (op < 0.999);
  if (useGroup)
    cairo_push_group(cr);

  ldock::ui::drawSoftShadow(cr, bgX, bgY, drawBgW, drawBgH, theme.roundingNormal,
                 theme.colors.colShadow, 7.0, 2.0);
  ldock::ui::drawRoundedRect(cr, bgX, bgY, drawBgW, drawBgH, theme.roundingNormal,
                  theme.m3.m3surfaceContainer, theme.colors.colLayer0Border,
                  1.0);

  cairo_save(cr);
  roundedRectPath(cr, bgX, bgY, drawBgW, drawBgH, theme.roundingNormal);
  cairo_clip(cr);

  double offX = (w - bgW) * 0.5 - theme.elevationMargin;
  double offY = bgY - theme.elevationMargin;
  cairo_translate(cr, offX, offY);

  for (size_t i = 0; i < cards.size(); ++i) {
    const auto &c = cards[i];
    bool isCardHover = (static_cast<int>(i) == hoveredCard_);
    if (isCardHover) {
      ldock::ui::drawRoundedRect(cr, c.cardRect.x, c.cardRect.y, c.cardRect.w,
                      c.cardRect.h, theme.roundingSmall,
                      Color::transparentize(theme.colors.colOnLayer0, 0.93));
    }

    // Title + Close button
    double titleW = std::max(20.0, c.cardRect.w - kControlsH - 12.0);
    drawText(cr, c.title, theme.fontMain, theme.fontSmall, theme.m3.m3onSurface,
             c.cardRect.x + 6.0, c.cardRect.y, titleW, kControlsH,
             TextAlign::Left, false, 450);

    bool isCloseHover = (static_cast<int>(i) == hoveredClose_);
    if (isCloseHover) {
      ldock::ui::drawRoundedRect(cr, c.closeRect.x + 2, c.closeRect.y + 2,
                      c.closeRect.w - 4, c.closeRect.h - 4, 13.0,
                      Color::transparentize(theme.colors.colOnLayer0, 0.88));
    }
    ldock::ui::drawMaterialSymbol(cr, "close", theme.fontNormal, theme.m3.m3onSurface,
                       c.closeRect.x + c.closeRect.w * 0.5,
                       c.closeRect.y + c.closeRect.h * 0.5);

    // Live window thumbnail
    cairo_surface_t *cap = wl_.getWindowCaptureSurface(c.toplevelId);
    if (cap) {
      drawSurfaceScaled(cr, cap, c.thumbRect.x, c.thumbRect.y, c.thumbRect.w,
                        c.thumbRect.h, theme.roundingSmall);
    } else {
      ldock::ui::drawRoundedRect(cr, c.thumbRect.x, c.thumbRect.y, c.thumbRect.w,
                      c.thumbRect.h, theme.roundingSmall,
                      theme.colors.colLayer1);
      std::string iconName =
          desktop_.guessIcon(entry_.appId, [this](const std::string &n) {
            return icons_.iconExists(n);
          });
      if (auto *iconSurf = icons_.getIconSurface(iconName, 48)) {
        drawSurfaceScaled(cr, iconSurf,
                          c.thumbRect.x + (c.thumbRect.w - 48) * 0.5,
                          c.thumbRect.y + (c.thumbRect.h - 48) * 0.5, 48, 48);
      }
    }
  }

  cairo_restore(cr);

  if (useGroup) {
    cairo_pop_group_to_source(cr);
    cairo_paint_with_alpha(cr, op);
  }
}

void PreviewPopup::handleMotion(double x, double y) {
  pointerX_ = x;
  pointerY_ = y;
  std::vector<CardLayout> cards;
  double bgW = 0.0, bgH = 0.0;
  computeLayout(cards, bgW, bgH);

  int nextCard = -1;
  int nextClose = -1;
  for (size_t i = 0; i < cards.size(); ++i) {
    if (cards[i].closeRect.contains(x, y)) {
      nextClose = static_cast<int>(i);
      nextCard = static_cast<int>(i);
      break;
    }
    if (cards[i].cardRect.contains(x, y)) {
      nextCard = static_cast<int>(i);
      break;
    }
  }
  if (nextCard != hoveredCard_ || nextClose != hoveredClose_) {
    hoveredCard_ = nextCard;
    hoveredClose_ = nextClose;
    wl_.setCursor(nextCard >= 0 ? CursorKind::Pointer : CursorKind::Default);
    surface_.requestFrame();
  }
}

void PreviewPopup::handleButton(uint32_t button, bool pressed, double x,
                                double y) {
  handleMotion(x, y);
  if (pressed) {
    pressedCard_ = hoveredCard_;
    pressedClose_ = hoveredClose_;
    return;
  }

  std::vector<CardLayout> cards;
  double bgW = 0.0, bgH = 0.0;
  computeLayout(cards, bgW, bgH);

  if (button == BTN_LEFT) {
    if (hoveredClose_ >= 0 && hoveredClose_ == pressedClose_ &&
        hoveredClose_ < static_cast<int>(cards.size())) {
      wl_.closeToplevel(cards[hoveredClose_].toplevelId);
    } else if (hoveredCard_ >= 0 && hoveredCard_ == pressedCard_ &&
               hoveredCard_ < static_cast<int>(cards.size())) {
      wl_.activateToplevel(cards[hoveredCard_].toplevelId);
      hideImmediate();
    }
  } else if (button == BTN_MIDDLE) {
    if (hoveredCard_ >= 0 && hoveredCard_ < static_cast<int>(cards.size())) {
      wl_.closeToplevel(cards[hoveredCard_].toplevelId);
    }
  }
  pressedCard_ = -1;
  pressedClose_ = -1;
}

void PreviewPopup::handleDndEnter(double x, double y) {
  if (show_ || visible_) {
    shouldShow_ = true;
    timerPending_ = false;
  }
  handleDndMotion(x, y);
}

void PreviewPopup::handleDndMotion(double x, double y) {
  std::vector<CardLayout> cards;
  double bgW = 0.0, bgH = 0.0;
  computeLayout(cards, bgW, bgH);
  for (const auto &c : cards) {
    if (c.cardRect.contains(x, y)) {
      wl_.activateToplevel(c.toplevelId);
      break;
    }
  }
}

} // namespace ldock::ui

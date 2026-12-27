#pragma once

#include "core/ConfigManager.hpp"
#include "core/Types.hpp"
#include "services/DesktopEntries.hpp"
#include "services/IconTheme.hpp"
#include "wayland/WaylandApp.hpp"

#include <functional>
#include <string>
#include <vector>

namespace ldock::ui {

class PreviewPopup {
public:
  PreviewPopup(WaylandApp &wl, ConfigManager &cfg, IconTheme &icons,
               DesktopEntries &desktop);
  ~PreviewPopup();

  void scheduleShow(wl_output *output, double anchorCenterX,
                    double dockActiveSurfaceHeight,
                    const TaskbarAppEntry &entry, bool fastDrag,
                    uint64_t nowMs);
  void scheduleHide(uint64_t nowMs);
  void hideImmediate();
  void updateAnchorAndEntry(double anchorCenterX,
                            double dockActiveSurfaceHeight,
                            const TaskbarAppEntry &entry);
  void onToplevelTitleChanged(uint64_t toplevelId, const std::string &newTitle);

  bool isVisible() const { return visible_ || openOpacity_.value() > 0.01; }
  bool isShowing() const { return shouldShow_ && show_; }
  bool containsPointer() const { return pointerInside_; }
  const std::string &appId() const { return entry_.appId; }

  void tick(uint64_t nowMs);
  uint64_t nextWakeupMs(uint64_t nowMs) const;
  void requestRedraw() {
    if (surface_.isCreated())
      surface_.requestFrame();
  }

  std::function<void()> onVisibilityChanged;

private:
  void pruneUnusedCaptures();
  void openSurface(uint64_t nowMs);
  void closeSurface();
  void render(cairo_t *cr, int w, int h);
  void handleMotion(double x, double y);
  void handleButton(uint32_t button, bool pressed, double x, double y);
  void handleDndEnter(double x, double y);
  void handleDndMotion(double x, double y);

  struct CardLayout {
    Rect cardRect;
    Rect closeRect;
    Rect thumbRect;
    uint64_t toplevelId = 0;
    std::string title;
  };
  void computeLayout(std::vector<CardLayout> &outCards, double &outBgW,
                     double &outBgH) const;

  WaylandApp &wl_;
  ConfigManager &cfg_;
  IconTheme &icons_;
  DesktopEntries &desktop_;

  LayerSurface surface_;
  wl_output *output_ = nullptr;
  TaskbarAppEntry entry_;
  double anchorCenterX_ = 0.0;
  double dockSurfaceHeight_ = 69.0;

  bool shouldShow_ = false;
  bool show_ = false;
  bool visible_ = false;
  bool pointerInside_ = false;
  uint64_t timerDueMs_ = 0;
  bool timerPending_ = false;

  double pointerX_ = -1.0;
  double pointerY_ = -1.0;
  int hoveredCard_ = -1;
  int hoveredClose_ = -1;
  int pressedCard_ = -1;
  int pressedClose_ = -1;

  AnimValue openOpacity_{0.0};
  AnimValue animBgW_{0.0};
  AnimValue animBgH_{0.0};

  static constexpr double kMaxPreviewW = 300.0;
  static constexpr double kMaxPreviewH = 200.0;
  static constexpr double kControlsH = 30.0;
  static constexpr double kCardPad = 5.0;
};

} // namespace ldock::ui

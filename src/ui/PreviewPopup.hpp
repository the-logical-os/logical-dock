#pragma once

#include "core/ConfigManager.hpp"
#include "core/Types.hpp"
#include "services/DesktopEntries.hpp"
#include "services/IconTheme.hpp"

#include <logical-toolkit/SurfaceHost.hpp>

#include <climits>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ldock::ui {

class PreviewPopup {
public:
  PreviewPopup(ltk::wayland::AppLoop &wl,
               ltk::wayland::ForeignToplevelManager &toplevels,
               ConfigManager &cfg, IconTheme &icons, DesktopEntries &desktop);
  ~PreviewPopup();

  void scheduleShow(wl_output *output, double anchorCenterX,
                    double dockActiveSurfaceHeight,
                    const TaskbarAppEntry &entry, bool fastDrag,
                    uint64_t nowMs);
  void scheduleHide(uint64_t nowMs);
  void hideImmediate();
  void setTheme(const ltk::Theme &theme) { host_.setTheme(theme); }
  void updateAnchorAndEntry(double anchorCenterX,
                            double dockActiveSurfaceHeight,
                            const TaskbarAppEntry &entry);
  void onToplevelTitleChanged(uint64_t toplevelId, const std::string &newTitle);
  void onCaptureReady(uint64_t toplevelId);

  bool isVisible() const { return visible_ || host_.isPopupClosing(); }
  bool isShowing() const { return shouldShow_ && show_; }
  bool isPendingFor(const std::string &appId) const {
    return shouldShow_ && timerPending_ && entry_.appId == appId;
  }
  bool containsPointer() const { return pointerInside_; }
  const std::string &appId() const { return entry_.appId; }

  void tick(uint64_t nowMs);
  uint64_t nextWakeupMs(uint64_t nowMs) const;
  void requestRedraw() {
    if (surface_.isCreated())
      host_.requestRedraw();
  }

  std::function<void()> onVisibilityChanged;

private:
  struct CardInfo {
    uint64_t toplevelId = 0;
    std::string title;
    double thumbW = 140.0;
    double thumbH = 88.0;
    ltk::Image capture;
    ltk::WidgetId nodeId = 0;
  };

  void pruneUnusedCaptures();
  ltk::Image syncCaptureImage(uint64_t toplevelId);
  void computeLayout(std::vector<CardInfo> &outCards, double &outBgW,
                     double &outBgH);
  void buildUi(ltk::UiContext &ui);
  void openSurface(uint64_t nowMs, bool triggerPivot = false);
  void closeSurface();
  void handleDndEnter(double x, double y);
  void handleDndMotion(double x, double y);

  ltk::wayland::AppLoop &wl_;
  ltk::wayland::ForeignToplevelManager &toplevels_;
  ConfigManager &cfg_;
  IconTheme &icons_;
  DesktopEntries &desktop_;

  ltk::wayland::LayerSurface surface_;
  ltk::SurfaceHost host_;
  wl_output *output_ = nullptr;
  TaskbarAppEntry entry_;
  double anchorCenterX_ = 0.0;
  double dockSurfaceHeight_ = 69.0;

  std::unordered_map<uint64_t, std::pair<uint64_t, ltk::Image>> captureCache_;
  std::vector<CardInfo> lastCards_;

  bool shouldShow_ = false;
  bool show_ = false;
  bool visible_ = false;
  bool pointerInside_ = false;
  uint64_t timerDueMs_ = 0;
  bool timerPending_ = false;
  int lastLeftMargin_ = INT_MIN;
  int lastBottomMargin_ = INT_MIN;
  int lastSurfW_ = 0;
  int lastSurfH_ = 0;
  double lastLayoutBgW_ = 0.0;
  double lastLayoutBgH_ = 0.0;

  SpringValue animBgW_{0.0};
  SpringValue animBgH_{0.0};

  static constexpr double kMaxPreviewW = 300.0;
  static constexpr double kMaxPreviewH = 200.0;
  static constexpr double kControlsH = 30.0;
  static constexpr double kCardPad = 5.0;
};

} // namespace ldock::ui

#pragma once

#include "core/ConfigManager.hpp"
#include "core/Types.hpp"
#include "services/DesktopEntries.hpp"
#include "services/HyprlandClient.hpp"
#include "services/IconTheme.hpp"
#include "services/ProgressTracker.hpp"
#include "services/TaskbarApps.hpp"
#include "ui/ContextMenu.hpp"
#include "ui/FolderPopup.hpp"
#include "ui/PreviewPopup.hpp"

#include <logical-toolkit/SurfaceHost.hpp>

#include <climits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ldock::ui {

class DockWindow {
public:
  DockWindow(ltk::wayland::AppLoop &wl,
             ltk::wayland::ForeignToplevelManager &toplevels,
             ConfigManager &cfg, IconTheme &icons, DesktopEntries &desktop,
             TaskbarApps &taskbar, HyprlandClient &hypr,
             ProgressTracker &progress, ltk::wayland::OutputInfo *output);
  ~DockWindow();

  wl_output *wlOutput() const { return wlOutput_; }
  const ltk::wayland::OutputInfo *liveOutput() const {
    return wlOutput_ ? wl_.findOutputByWl(wlOutput_) : nullptr;
  }
  const std::string &outputName() const { return outputName_; }
  FolderPopup &folderPopup() { return folderPopup_; }
  ContextMenu &contextMenu() { return contextMenu_; }
  PreviewPopup &previewPopup() { return previewPopup_; }
  bool isRevealedOnScreen() const;

  void onModelUpdated(uint64_t nowMs);
  void onToplevelTitleChanged(const std::shared_ptr<ToplevelInfo> &tl);
  void onProgressUpdated(uint64_t nowMs);
  void onConfigOrThemeChanged(uint64_t nowMs);
  void tick(uint64_t nowMs);
  uint64_t nextWakeupMs(uint64_t nowMs) const;
  void requestRedraw();
  void setPinned(bool pinned);
  void togglePinned();
  void setExternalHidden(bool hidden, uint64_t nowMs);
  bool externalHidden() const { return externalHidden_; }

  static bool computeRevealState(bool enabled, bool externalHidden, bool pinned,
                                 bool hideForFullscreen, bool hoverToReveal,
                                 bool hovered, bool interactionActive,
                                 bool anyActiveToplevel, double activeH,
                                 double hoverRegionH,
                                 double &outTargetBottomOffset);
  static ltk::wayland::Layer computeExternalLayer(
      ltk::wayland::Layer baseLayer, bool externalHidden, bool slideAnimating,
      bool &inOutElevated, uint32_t layerShellVersion = 2) {
    if (layerShellVersion < 2) {
      inOutElevated = false;
      return baseLayer;
    }
    if (externalHidden) {
      inOutElevated = true;
      return ltk::wayland::Layer::Overlay;
    }
    if (inOutElevated && !slideAnimating) {
      inOutElevated = false;
    }
    return inOutElevated ? ltk::wayland::Layer::Overlay : baseLayer;
  }

  std::function<void()> onRequestModelRebuild;

  struct SnapshotItem {
    std::string appId;
    std::string iconName;
    int windowCount = 0;
    bool active = false;
    bool isFolder = false;
    bool isSeparator = false;
    ProgressInfo progress{};
  };

  // Pure declarative dock strip builder shared with offscreen snapshot tests.
  static void buildSnapshotDock(ltk::UiContext &ui, const DockConfig &cfg,
                                IconTheme &icons,
                                const std::vector<SnapshotItem> &items,
                                bool pinned, int hoveredIndex,
                                const std::string &tooltipText,
                                double tooltipCenterOffset);

private:
  struct ButtonAnimState {
    bool initialized = false;
    AnimValue entranceY{40.0};
    AnimValue entranceOpacity{0.0};
    AnimValue entranceScale{0.88};
    SpringValue shiftX{0.0};
    AnimValue iconY{0.0};
    AnimValue iconScale{1.0};
    SpringValue progressWidth{0.0};
    ProgressInfo lastProgress{};
    int popPhase = 0;
    int lastFocused = -1;
  };

  struct LayoutSlot {
    enum class Kind { Pin, DockResizeSep, Apps, Search, AppEntry };
    Kind kind = Kind::AppEntry;
    int dockEntryIndex = -1;
    TaskbarAppEntry entry;
    Rect rect;
    double baseX = 0.0;
    bool visible = true;
  };

  void createSurface();
  void computeDesiredSurfaceSize(int &outW, int &outH) const;
  void syncSurfaceSize();
  double slotScreenCenterX(const LayoutSlot &s) const;
  bool computeRevealTarget(double &outTargetBottomOffset) const;
  void computeSlots(std::vector<LayoutSlot> &outSlots, double &outDockBgX,
                    double &outDockBgW, double &outDockBgY, double &outDockBgH,
                    double &outAppsStartX, double &outAppsW,
                    bool useTargetWidths = false) const;
  ButtonAnimState &animForKey(const std::string &key, int index,
                              uint64_t nowMs);
  bool syncProgressAnimations(uint64_t nowMs);
  void syncAppsExtraWidth(uint64_t nowMs);
  void updateTooltipState(uint64_t nowMs,
                          const std::vector<LayoutSlot> *precomputedSlots = nullptr);
  void setDesiredCursor(ltk::wayland::CursorKind kind);
  void refreshCachedBottomOffset();
  void restoreSquishedIcons(uint64_t nowMs, const std::string &excludeKey = "");
  void rebuildModelFromToplevels(uint64_t nowMs);
  double popupAnchorYFromBottom(bool refreshOffset = false);

  void buildDockUi(ltk::UiContext &ui);
  void buildDragOverlayUi(ltk::UiContext &ui);
  void updateDragOverlaySurface(bool forceRedraw = false);
  void updateInputRegionAndExclusiveZone(
      const Rect *precomputedBgRect = nullptr);
  void syncExternalLayer(bool allowCommit = true);

  void handlePointerLeave();
  void handlePointerMotion(double x, double y,
                           std::vector<LayoutSlot> *outSlots = nullptr,
                           Rect *outBgRect = nullptr);
  void handlePointerButton(uint32_t button, bool pressed, double x, double y);

  void handleDndEnter(double x, double y, const std::vector<std::string> &uris);
  void handleDndMotion(double x, double y);
  void handleDndLeave();
  void handleDndDrop(double x, double y, const std::vector<std::string> &uris);

  void triggerAppClick(const LayoutSlot &slot, double bgY,
                       ButtonAnimState &anim, uint64_t nowMs);
  void triggerButtonAnim(ButtonAnimState &anim, bool isRunning, uint64_t nowMs);
  void openContextMenuForSlot(const LayoutSlot &slot, double bgY,
                              uint64_t nowMs);

  double effectiveDockHeight() const;
  double dockScale() const;
  double slotWidth() const;
  double getVisualShiftForIndex(int dockIdx) const;
  int findExternalInsertIndex(double localXInApps) const;
  std::string resolveIconForEntry(const TaskbarAppEntry &entry) const;
  std::string tooltipForSlot(const LayoutSlot &slot) const;

  ltk::wayland::AppLoop &wl_;
  ltk::wayland::ForeignToplevelManager &toplevels_;
  ConfigManager &cfg_;
  IconTheme &icons_;
  DesktopEntries &desktop_;
  TaskbarApps &taskbar_;
  HyprlandClient &hypr_;
  ProgressTracker &progress_;

  wl_output *wlOutput_ = nullptr;
  std::string outputName_;
  ltk::wayland::LayerSurface dockSurface_;
  ltk::SurfaceHost dockHost_;
  ltk::wayland::LayerSurface dragOverlaySurface_;
  ltk::SurfaceHost dragOverlayHost_;
  int targetDockSurfW_ = 0;
  int targetDockSurfH_ = 0;

  PreviewPopup previewPopup_;
  ContextMenu contextMenu_;
  FolderPopup folderPopup_;

  bool pinned_ = false;
  bool externalHidden_ = false;
  ltk::wayland::Layer baseLayer_ = ltk::wayland::Layer::Overlay;
  ltk::wayland::Layer currentLayer_ = ltk::wayland::Layer::Overlay;
  bool externalLayerElevated_ = false;
  bool dockHovered_ = false;
  bool isResizingDock_ = false;
  ltk::wayland::CursorKind desiredCursor_ = ltk::wayland::CursorKind::Default;
  double dragDockHeight_ = 56.0;
  double resizeStartDistFromBottom_ = 0.0;
  double resizeStartDockHeight_ = 56.0;
  SpringValue effectiveHeightAnim_{56.0};
  SpringValue bottomMarginAnim_{0.0};
  SpringValue searchWidthAnim_{146.0};
  SpringValue appsExtraWidthAnim_{0.0};

  double pointerX_ = -1.0;
  double pointerY_ = -1.0;
  bool pointerDown_ = false;
  uint32_t pressedButton_ = 0;
  double pressStartX_ = 0.0;
  double pressStartY_ = 0.0;
  std::string hoveredKey_;
  std::string pressedKey_;
  int hoveredDockIndex_ = -999;

  std::string tooltipSlotKey_;
  std::string tooltipText_;
  double tooltipCenterX_ = 0.0;
  SpringValue tooltipProgress_{0.0};

  uint64_t startupMs_ = 0;
  bool startupStaggerActive_ = true;

  bool searchHovered_ = false;
  bool searchPressed_ = false;
  bool sepHovered_ = false;
  bool pinHovered_ = false;
  bool pinPressed_ = false;

  bool isDraggingApp_ = false;
  std::string draggingAppId_;
  int dragSourceIndex_ = -1;
  int dragTargetIndex_ = -1;
  double dragStartIconCenterX_ = 0.0;
  double dragStartIconCenterY_ = 0.0;
  double dragVisualDx_ = 0.0;
  double dragVisualDy_ = 0.0;
  bool dragFloatingActive_ = false;
  bool dragOutsideDock_ = false;
  bool dragOutsideCanRemove_ = false;
  bool lastDragRenderCanRemove_ = false;
  bool dragOutsideIsApps_ = false;
  std::string dragOutsideIconName_;
  double dragOverlayX_ = 0.0;
  double dragOverlayY_ = 0.0;
  int lastDragOverlayLeft_ = INT_MIN;
  int lastDragOverlayTop_ = INT_MIN;
  bool dragPoofActive_ = false;
  bool dragSnapActive_ = false;
  bool snapCommitPending_ = false;
  SpringValue dragSnapX_{0.0};
  SpringValue dragSnapY_{0.0};
  AnimValue poofScale_{1.0};
  AnimValue poofOpacity_{1.0};

  bool dndHoveringDock_ = false;
  bool externalFolderDragActive_ = false;
  std::string externalFolderCandidatePath_;
  int externalFolderInsertIndex_ = -1;
  double dndX_ = 0.0;
  double dndY_ = 0.0;
  SpringValue folderPlaceholderX_{0.0};
  SpringValue folderPlaceholderOpacity_{0.0};
  uint64_t dndActivateDueMs_ = 0;
  int dndActivateSlotIdx_ = -999;

  std::unordered_map<std::string, ButtonAnimState> animStates_;
  bool hasIndeterminateProgress_ = false;
  int lastExclusiveZone_ = -1;
  int cachedSurfBottomOffset_ = 0;

  static constexpr double kDockElevation = 8.0;
  static constexpr double kSurfaceTopExtra = 52.0;
  static constexpr int kDragOverlaySize = 112;
};

} // namespace ldock::ui

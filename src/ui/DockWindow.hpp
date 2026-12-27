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
#include "wayland/WaylandApp.hpp"

#include <climits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ldock::ui {

class DockWindow {
public:
  DockWindow(WaylandApp &wl, ConfigManager &cfg, IconTheme &icons,
             DesktopEntries &desktop, TaskbarApps &taskbar,
             HyprlandClient &hypr, ProgressTracker &progress,
             OutputInfo *output);
  ~DockWindow();

  wl_output *wlOutput() const { return output_ ? output_->output : nullptr; }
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

private:
  struct ButtonAnimState {
    bool initialized = false;
    AnimValue entranceY{40.0};
    AnimValue entranceOpacity{0.0};
    AnimValue entranceScale{0.88};
    AnimValue shiftX{0.0};
    AnimValue iconY{0.0};
    AnimValue iconScale{1.0};
    AnimValue progressWidth{0.0};
    ProgressInfo lastProgress{};
    AnimValue rippleRadius{0.0};
    AnimValue rippleOpacity{0.0};
    double rippleCenterX = 0.0;
    double rippleCenterY = 0.0;
    int popPhase = 0; // 0=idle, 1=popUp/jelly1, 2=popDown/jelly2, 3=jelly3
    int lastFocused = -1;

    // Bottom indicator animations (unscaled base units, multiplied by
    // dockScale() on render)
    bool indicatorInitialized = false;
    AnimValue dotWidth[3]{AnimValue{0.0}, AnimValue{0.0}, AnimValue{0.0}};
    AnimValue dotActive[3]{AnimValue{0.0}, AnimValue{0.0}, AnimValue{0.0}};
    int prevDotCount = 0;
    AnimValue squircleDotSize{4.0};
    AnimValue squircleDotActive{0.0};
    AnimValue folderBarWidth{0.0};
  };

  struct LayoutSlot {
    enum class Kind { Pin, DockResizeSep, Apps, Search, AppEntry };
    Kind kind = Kind::AppEntry;
    int dockEntryIndex = -1; // index into taskbar_.dockEntries()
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
  void syncIndicatorAnimations(uint64_t nowMs);
  bool syncProgressAnimations(uint64_t nowMs);
  void syncAppsExtraWidth(uint64_t nowMs, double durationMs = 200.0,
                          EasingType easing = EasingType::ExpressiveEffects);
  void updateTooltipState(uint64_t nowMs);
  double popupAnchorYFromBottom(bool refreshOffset = false);

  void renderDock(cairo_t *cr, int w, int h);
  void renderDragOverlay(cairo_t *cr, int w, int h);
  void updateDragOverlaySurface(bool forceRedraw = false);
  void updateInputRegionAndExclusiveZone();

  void handlePointerEnter(double x, double y);
  void handlePointerLeave();
  void handlePointerMotion(double x, double y);
  void handlePointerButton(uint32_t button, bool pressed, double x, double y);

  void handleDndEnter(double x, double y, const std::vector<std::string> &uris);
  void handleDndMotion(double x, double y);
  void handleDndLeave();
  void handleDndDrop(double x, double y, const std::vector<std::string> &uris);

  void triggerAppClick(const TaskbarAppEntry &entry, ButtonAnimState &anim,
                       uint64_t nowMs);
  void triggerButtonAnim(ButtonAnimState &anim, bool isRunning, uint64_t nowMs);
  void triggerRipple(ButtonAnimState &anim, double localX, double localY,
                     uint64_t nowMs);
  void fadeRipple(ButtonAnimState &anim, uint64_t nowMs);
  void openContextMenuForSlot(const LayoutSlot &slot, uint64_t nowMs);

  double effectiveDockHeight() const;
  double dockScale() const;
  double slotWidth() const;
  double getVisualShiftForIndex(int dockIdx) const;
  int findExternalInsertIndex(double localXInApps) const;
  std::string resolveIconForEntry(const TaskbarAppEntry &entry) const;
  std::string tooltipForSlot(const LayoutSlot &slot) const;

  WaylandApp &wl_;
  ConfigManager &cfg_;
  IconTheme &icons_;
  DesktopEntries &desktop_;
  TaskbarApps &taskbar_;
  HyprlandClient &hypr_;
  ProgressTracker &progress_;

  OutputInfo *output_ = nullptr;
  std::string outputName_;
  LayerSurface dockSurface_;
  LayerSurface dragOverlaySurface_;
  int targetDockSurfW_ = 0;
  int targetDockSurfH_ = 0;

  PreviewPopup previewPopup_;
  ContextMenu contextMenu_;
  FolderPopup folderPopup_;

  // Dock state
  bool pinned_ = false;
  bool dockHovered_ = false;
  bool isResizingDock_ = false;
  double dragDockHeight_ = 56.0;
  double resizeStartDistFromBottom_ = 0.0;
  double resizeStartDockHeight_ = 56.0;
  AnimValue effectiveHeightAnim_{56.0};
  AnimValue bottomMarginAnim_{0.0};
  AnimValue searchWidthAnim_{146.0};
  AnimValue appsExtraWidthAnim_{0.0};
  AnimValue pinHeightAnim_{35.0};

  double pointerX_ = -1.0;
  double pointerY_ = -1.0;
  bool pointerDown_ = false;
  uint32_t pressedButton_ = 0;
  double pressStartX_ = 0.0;
  double pressStartY_ = 0.0;
  std::string hoveredKey_;
  std::string pressedKey_;
  int hoveredDockIndex_ = -999;

  // Tooltip state (StyledToolTipContent replication)
  std::string tooltipSlotKey_;
  std::string tooltipText_;
  double tooltipCenterX_ = 0.0;
  AnimValue tooltipProgress_{0.0};

  // Startup stagger
  uint64_t startupMs_ = 0;
  bool startupStaggerActive_ = true;

  // Search/control button hover/press state
  bool searchHovered_ = false;
  bool searchPressed_ = false;
  bool sepHovered_ = false;
  bool pinHovered_ = false;
  bool pinPressed_ = false;

  // 2D Drag-and-drop reorder / unpin state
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
  AnimValue dragSnapX_{0.0};
  AnimValue dragSnapY_{0.0};
  AnimValue poofScale_{1.0};
  AnimValue poofOpacity_{1.0};

  // External folder/file DnD state
  bool dndHoveringDock_ = false;
  bool externalFolderDragActive_ = false;
  std::string externalFolderCandidatePath_;
  int externalFolderInsertIndex_ = -1;
  AnimValue folderPlaceholderX_{0.0};
  AnimValue folderPlaceholderOpacity_{0.0};
  uint64_t dndActivateDueMs_ = 0;
  int dndActivateSlotIdx_ = -999;

  std::unordered_map<std::string, ButtonAnimState> animStates_;
  bool hasIndeterminateProgress_ = false;
  int lastExclusiveZone_ = -1;
  int cachedSurfBottomOffset_ = 0;

  static constexpr double kDockElevation = 8.0;
  static constexpr double kSurfaceTopExtra =
      52.0; // room for PopupToolTip above dock
  static constexpr int kDragOverlaySize = 112;
};

} // namespace ldock::ui

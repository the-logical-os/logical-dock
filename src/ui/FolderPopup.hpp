#pragma once

#include "core/ConfigManager.hpp"
#include "core/Types.hpp"
#include "services/DesktopEntries.hpp"
#include "services/IconTheme.hpp"
#include "services/TaskbarApps.hpp"

#include <logical-toolkit/SurfaceHost.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct zwlr_layer_surface_v1;

namespace ldock::ui {

class FolderPopup {
public:
  struct FileItem {
    std::string name;
    std::string path;
    std::string sizeText;
    bool isDir = false;
    bool isImage = false;
    uint64_t sizeBytes = 0;
    int64_t sortTimeNs = 0;
    std::string iconName;
  };

  FolderPopup(ltk::wayland::AppLoop &wl, ConfigManager &cfg, IconTheme &icons,
              TaskbarApps &taskbar);
  ~FolderPopup();

  void openForFolder(zwlr_layer_surface_v1 *parentDockLayer, int anchorLocalX,
                     int anchorLocalY, const std::string &folderAppId,
                     uint64_t nowMs);
  void close(uint64_t nowMs);
  void hideImmediate();
  void setTheme(const ltk::Theme &theme) {
    transitionSnapshot_ = {};
    host_.setTheme(theme);
  }

  bool isVisible() const { return visible_ || closing_; }
  bool isShowing() const { return show_; }
  const std::string &activeAppId() const {
    return show_ ? targetAppId_ : emptyStr_;
  }
  void requestRedraw() {
    if (surface_.isCreated())
      host_.requestRedraw();
  }

  void tick(uint64_t nowMs);
  uint64_t nextWakeupMs(uint64_t nowMs) const;

  // Declarative builder shared with offscreen snapshot tests.
  static void buildDeclarativePopup(
      ltk::UiContext &ui, const std::string &folderTitle,
      const std::vector<FileItem> &items, IconTheme &icons, bool gridMode,
      bool sortByDate, bool showHidden, bool canGoBack, double bodyHeight,
      double revealProgress, bool dndHover, const std::string &toast,
      bool hasActionOverlay, const FileItem &actionTarget,
      std::function<void()> onBack, std::function<void()> onToggleGrid,
      std::function<void()> onToggleSort, std::function<void()> onToggleHidden,
      std::function<void()> onOpenFolder,
      std::function<void(const FileItem &)> onItemClick,
      std::function<void(const FileItem &)> onItemRightClick,
      std::function<void(const FileItem &, ltk::Vec2 delta, int phase)>
          onItemDrag,
      std::function<void()> onDismissOverlay,
      std::function<void(int actionIdx)> onOverlayAction,
      std::function<void(const FileItem &, ltk::WidgetId)> onRecordItemId = {},
      std::function<void(ltk::WidgetId)> onRecordScrollId = {},
      double revealAlpha = -1.0, ltk::Vec2 revealPivot = {-1.0, -1.0});

  std::function<void()> onVisibilityChanged;

private:
  bool gridMode() const { return cfg_.config().folderGridMode; }
  bool sortByDate() const { return cfg_.config().folderSortByDate; }
  bool showHidden() const { return cfg_.config().folderShowHidden; }

  void loadDirectory();
  void updateDirWatch();
  void processInotify();
  void navigateInto(const std::string &path);
  void navigateBack();
  void resetScroll();
  void showToast(const std::string &msg, uint64_t nowMs);

  double targetBodyHeight() const;
  double targetTotalHeight() const;

  void buildUi(ltk::UiContext &ui);
  void openSurface(uint64_t nowMs);
  void closeSurface();
  void resetDragState();
  void handleDndDrop(const std::vector<std::string> &uris);
  void startDragForItem(const FileItem &item);
  void handleOverlayAction(int actionIdx);

  static std::string guessMimeIconByName(const std::string &fileName);
  static bool isImageFile(const std::string &fileName);
  static std::string formatSize(uint64_t bytes);

  ltk::wayland::AppLoop &wl_;
  ConfigManager &cfg_;
  IconTheme &icons_;
  TaskbarApps &taskbar_;
  ltk::wayland::PopupSurface surface_;
  ltk::SurfaceHost host_;

  zwlr_layer_surface_v1 *parentDockLayer_ = nullptr;
  int anchorLocalX_ = 0;
  int anchorLocalY_ = 0;
  std::string targetAppId_;
  std::string rootFolderPath_;
  std::string currentPath_;
  std::vector<std::string> navStack_;

  std::vector<FileItem> items_;
  std::vector<std::pair<std::string, ltk::WidgetId>> itemNodeIds_;
  ltk::WidgetId scrollWidgetId_ = 0;
  bool resetScrollPending_ = false;

  bool show_ = false;
  bool visible_ = false;
  bool closing_ = false;
  bool closedByDrag_ = false;
  bool revealPendingStart_ = false;
  SpringValue revealProgress_{0.0};
  SpringValue revealAlpha_{0.0};
  SpringValue animBodyHeight_{140.0};

  ltk::Image transitionSnapshot_;
  int snapshotW_ = 0;
  int snapshotH_ = 0;
  double snapshotScale_ = 0.0;
  double snapshotBodyH_ = 0.0;

  std::string lastClearedAppId_;
  uint64_t lastClearedTimeMs_ = 0;

  bool hasActionTarget_ = false;
  FileItem actionTarget_;
  std::string statusToast_;
  uint64_t toastExpireMs_ = 0;

  bool dragArmed_ = false;
  bool leftButtonDown_ = false;
  bool dragStarted_ = false;
  double dragAccumX_ = 0.0;
  double dragAccumY_ = 0.0;
  bool dndHoverOverPopup_ = false;

  int inotifyFd_ = -1;
  int inotifyWd_ = -1;
  int inotifyWatch_ = 0;
  uint64_t dirReloadAtMs_ = 0;

  inline static const std::string emptyStr_;

  static constexpr double kPopupWidth = 368.0;
  static constexpr double kHeaderHeight = 42.0;
  static constexpr double kPopupPadding = 8.0;
  static constexpr double kMaxBodyHeight = 356.0;
  static constexpr double kMinBodyHeight = 112.0;
};

} // namespace ldock::ui

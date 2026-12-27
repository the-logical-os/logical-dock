#pragma once

#include "core/ConfigManager.hpp"
#include "core/Types.hpp"
#include "services/DesktopEntries.hpp"
#include "services/IconTheme.hpp"
#include "services/TaskbarApps.hpp"
#include "wayland/WaylandApp.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ldock::ui {

class FolderPopup {
public:
  FolderPopup(WaylandApp &wl, ConfigManager &cfg, IconTheme &icons,
              TaskbarApps &taskbar);
  ~FolderPopup();

  void openForFolder(wl_output *output, double anchorCenterX,
                     double dockActiveSurfaceHeight,
                     const std::string &folderAppId, uint64_t nowMs);
  void close(uint64_t nowMs);
  void hideImmediate();

  bool isVisible() const { return visible_ || openProgress_.value() > 0.001; }
  bool isShowing() const { return show_; }
  const std::string &activeAppId() const {
    return show_ ? targetAppId_ : emptyStr_;
  }
  int inotifyFd() const { return inotifyFd_; }
  void processInotify();
  void requestRedraw() { surface_.requestFrame(); }
  void invalidateChromeCache();

  void tick(uint64_t nowMs);
  uint64_t nextWakeupMs(uint64_t nowMs) const;

  std::function<void()> onVisibilityChanged;

private:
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

  struct HeaderBtn {
    Rect rect;
    std::string icon;
    bool active = false;
    bool visible = true;
    std::function<void()> onClick;
  };

  struct OverlayActionRow {
    Rect rect;
    std::string icon;
    std::string label;
    bool destructive = false;
    std::function<void()> onClick;
  };

  bool gridMode() const { return cfg_.config().folderGridMode; }
  bool sortByDate() const { return cfg_.config().folderSortByDate; }
  bool showHidden() const { return cfg_.config().folderShowHidden; }

  void loadDirectory();
  void updateDirWatch();
  void navigateInto(const std::string &path);
  void navigateBack();
  void showToast(const std::string &msg, uint64_t nowMs);

  double targetBodyHeight() const;
  double targetTotalHeight() const;
  double maxScroll() const;

  void openSurface(uint64_t nowMs);
  void closeSurface();
  void render(cairo_t *cr, int w, int h);

  void handleMotion(double x, double y);
  void handleButton(uint32_t button, bool pressed, double x, double y);
  void handleAxis(double dx, double dy);
  void handleKey(uint32_t keysym, uint32_t mods, const std::string &utf8);
  void handleDndDrop(double x, double y, const std::vector<std::string> &uris);

  std::vector<HeaderBtn> buildHeaderButtons() const;
  std::vector<OverlayActionRow> buildOverlayActions() const;
  void openActionOverlay(const FileItem &item);

  static std::string guessMimeIconByName(const std::string &fileName);
  static bool isImageFile(const std::string &fileName);
  static std::string formatSize(uint64_t bytes);
  static std::string encodeFileUri(const std::string &path);

  WaylandApp &wl_;
  ConfigManager &cfg_;
  IconTheme &icons_;
  TaskbarApps &taskbar_;
  LayerSurface surface_;

  wl_output *output_ = nullptr;
  std::string targetAppId_;
  std::string rootFolderPath_;
  std::string currentPath_;
  std::vector<std::string> navStack_;
  double anchorCenterX_ = 0.0;
  double dockSurfaceHeight_ = 69.0;

  std::vector<FileItem> items_;
  double scrollY_ = 0.0;

  bool show_ = false;
  bool visible_ = false;
  bool closedByDrag_ = false;
  AnimValue openProgress_{0.0};
  AnimValue dragHideProgress_{1.0};
  AnimValue animBodyHeight_{140.0};

  cairo_surface_t *chromeCache_ = nullptr;
  int chromeW_ = 0;
  int chromeH_ = 0;
  double chromeBoxH_ = 0.0;

  std::string lastClearedAppId_;
  uint64_t lastClearedTimeMs_ = 0;

  bool hasActionTarget_ = false;
  FileItem actionTarget_;
  int hoveredOverlayIdx_ = -1;

  std::string statusToast_;
  uint64_t toastExpireMs_ = 0;

  int hoveredHeaderBtn_ = -1;
  int hoveredItemIdx_ = -1;
  int pressedItemIdx_ = -1;
  bool pointerPressed_ = false;
  double pressX_ = 0.0;
  double pressY_ = 0.0;
  bool dragStarted_ = false;
  bool dndHoverOverPopup_ = false;

  int inotifyFd_ = -1;
  int inotifyWd_ = -1;
  uint64_t dirReloadAtMs_ = 0;

  inline static const std::string emptyStr_;

  static constexpr double kPopupWidth = 368.0;
  static constexpr double kHeaderHeight = 42.0;
  static constexpr double kPopupPadding = 8.0;
  static constexpr double kMaxBodyHeight = 356.0;
  static constexpr double kMinBodyHeight = 112.0;
};

} // namespace ldock::ui

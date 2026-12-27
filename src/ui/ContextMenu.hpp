#pragma once

#include "core/ConfigManager.hpp"
#include "core/Types.hpp"
#include "services/DesktopEntries.hpp"
#include "services/HyprlandClient.hpp"
#include "services/IconTheme.hpp"
#include "services/TaskbarApps.hpp"
#include "wayland/WaylandApp.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ldock::ui {

enum class ContextTargetKind { Apps, Search, Folder, App };

class ContextMenu {
public:
  ContextMenu(WaylandApp &wl, ConfigManager &cfg, IconTheme &icons,
              DesktopEntries &desktop, TaskbarApps &taskbar,
              HyprlandClient &hypr);
  ~ContextMenu();

  void open(wl_output *output, double anchorCenterX,
            double dockActiveSurfaceHeight, ContextTargetKind kind,
            const TaskbarAppEntry &entry, uint64_t nowMs);
  void close(uint64_t nowMs);
  void hideImmediate();

  bool isVisible() const { return visible_ || openProgress_.value() > 0.001; }
  bool isShowing() const { return show_; }
  int pickerFd() const { return pickerPipeFd_; }
  void processPickerPipe(uint64_t nowMs) { pollFolderPicker(nowMs); }

  void tick(uint64_t nowMs);
  uint64_t nextWakeupMs(uint64_t nowMs) const;

  std::function<void(const std::string &folderAppId)> onBrowseFolderRequested;
  std::function<void()> onVisibilityChanged;
  std::function<void()> onModelChanged;

private:
  enum class ItemKind { Action, SectionLabel, Separator };

  struct MenuItem {
    ItemKind kind = ItemKind::Action;
    std::string label;
    std::string materialIcon;
    std::string appIconName;
    bool destructive = false;
    bool checked = false;
    bool activeHighlight = false;
    double height = 34.0;
    Rect rect;
    std::function<void()> onClick;
  };

  void rebuildItems();
  void openSurface(uint64_t nowMs);
  void closeSurface();
  void render(cairo_t *cr, int w, int h);
  void handleMotion(double x, double y);
  void handleButton(uint32_t button, bool pressed, double x, double y);
  void launchFolderPicker();
  void pollFolderPicker(uint64_t nowMs);

  WaylandApp &wl_;
  ConfigManager &cfg_;
  IconTheme &icons_;
  DesktopEntries &desktop_;
  TaskbarApps &taskbar_;
  HyprlandClient &hypr_;

  LayerSurface surface_;
  wl_output *output_ = nullptr;
  ContextTargetKind targetKind_ = ContextTargetKind::App;
  TaskbarAppEntry entry_;
  std::shared_ptr<const DesktopEntry> desktopEntry_;
  double anchorCenterX_ = 0.0;
  double dockSurfaceHeight_ = 69.0;

  std::vector<MenuItem> items_;
  double menuW_ = 212.0;
  double menuH_ = 120.0;

  bool show_ = false;
  bool visible_ = false;
  AnimValue openProgress_{0.0};
  int hoveredIdx_ = -1;
  int pressedIdx_ = -1;

  // Async folder picker subprocess
  int pickerPipeFd_ = -1;
  pid_t pickerPid_ = -1;
  std::string pickerBuf_;
};

} // namespace ldock::ui

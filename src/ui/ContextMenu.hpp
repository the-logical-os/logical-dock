#pragma once

#include "core/ConfigManager.hpp"
#include "core/Types.hpp"
#include "services/DesktopEntries.hpp"
#include "services/HyprlandClient.hpp"
#include "services/IconTheme.hpp"
#include "services/TaskbarApps.hpp"

#include <logical-core/ProcessRunner.hpp>
#include <logical-toolkit/SurfaceHost.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

struct zwlr_layer_surface_v1;

namespace ldock::ui {

enum class ContextTargetKind { Apps, Search, Folder, App };

class ContextMenu {
public:
  ContextMenu(ltk::wayland::AppLoop &wl,
              ltk::wayland::ForeignToplevelManager &toplevels,
              ConfigManager &cfg, IconTheme &icons, DesktopEntries &desktop,
              TaskbarApps &taskbar, HyprlandClient &hypr);
  ~ContextMenu();

  void open(zwlr_layer_surface_v1 *parentDockLayer, int anchorLocalX,
            int anchorLocalY, ContextTargetKind kind,
            const TaskbarAppEntry &entry, uint64_t nowMs);
  void close(uint64_t nowMs);
  void hideImmediate();
  void setTheme(const ltk::Theme &theme) {
    transitionSnapshot_ = {};
    host_.setTheme(theme);
  }

  bool isVisible() const { return visible_ || closing_; }
  bool isShowing() const { return show_; }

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
    bool activeHighlight = false;
    double height = 34.0;
    std::function<void()> onClick;
  };

  void rebuildItems();
  void buildCard(ltk::UiContext &ui, bool interactive);
  void buildUi(ltk::UiContext &ui);
  void openSurface(uint64_t nowMs);
  void closeSurface();
  void launchFolderPicker();

  ltk::wayland::AppLoop &wl_;
  ltk::wayland::ForeignToplevelManager &toplevels_;
  ConfigManager &cfg_;
  IconTheme &icons_;
  DesktopEntries &desktop_;
  TaskbarApps &taskbar_;
  HyprlandClient &hypr_;

  ltk::wayland::PopupSurface surface_;
  ltk::SurfaceHost host_;
  zwlr_layer_surface_v1 *parentDockLayer_ = nullptr;
  int anchorLocalX_ = 0;
  int anchorLocalY_ = 0;

  ContextTargetKind targetKind_ = ContextTargetKind::App;
  TaskbarAppEntry entry_;
  std::shared_ptr<const DesktopEntry> desktopEntry_;

  std::vector<MenuItem> items_;
  double menuW_ = 212.0;
  double menuH_ = 120.0;

  bool show_ = false;
  bool visible_ = false;
  bool closing_ = false;
  bool revealPendingStart_ = false;
  SpringValue revealProgress_{0.0};
  SpringValue revealAlpha_{0.0};

  ltk::Image transitionSnapshot_;
  int snapshotW_ = 0;
  int snapshotH_ = 0;
  double snapshotScale_ = 0.0;

  lcore::ProcessRunner pickerRunner_;
  int pickerWatch_ = 0;
  bool pickerRunning_ = false;
};

} // namespace ldock::ui

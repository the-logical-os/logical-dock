#pragma once

#include <logical-toolkit/Ui.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct wl_output;

namespace ldock {

using ltk::AnimValue;
using ltk::Color;
using ltk::EasingType;
using ltk::Rect;
using ltk::SpringSpec;
using ltk::SpringValue;
using ltk::Vec2;
using ltk::evalEasing;

namespace DockMetrics {
inline constexpr double kElevationMargin = 10.0;
inline constexpr double kHyprlandGapsOut = 5.0;
inline constexpr double kWindowRounding = 18.0;
} // namespace DockMetrics

struct DockConfig {
  bool enable = true;
  bool monochromeIcons = true;
  bool squircleTiles = true;
  std::string searchStyle = "pill"; // "off", "icon", "pill", "input"
  double height = 56.0;
  double hoverRegionHeight = 2.0;
  bool pinnedOnStartup = false;
  bool hoverToReveal = true;
  bool hideWhenFullscreen = true;
  std::vector<std::string> pinnedApps = {"apps", "org.kde.dolphin", "kitty"};
  std::vector<std::string> ignoredAppRegexes;

  // Persistent folder popup settings
  bool folderSortByDate = true;
  bool folderGridMode = true;
  bool folderShowHidden = false;

  // Appearance fields read from system.json
  bool extraBackgroundTint = true;
  bool transparencyEnable = false;
  bool transparencyAutomatic = true;
  double backgroundTransparency = 0.11;
  double contentTransparency = 0.57;
  std::string fontMain = "Google Sans Flex";
  std::string fontNumbers = "Google Sans Flex";
  std::string wallpaperPath;
  std::string thumbnailPath;
};

struct ProgressInfo {
  double progress = -1.0;
  bool indeterminate = false;
  bool active = false;

  bool operator==(const ProgressInfo &o) const {
    return active == o.active && indeterminate == o.indeterminate &&
           std::abs(progress - o.progress) < 1e-4;
  }
  bool operator!=(const ProgressInfo &o) const { return !(*this == o); }
};

struct DesktopAction {
  std::string id;
  std::string name;
  std::string icon;
  std::string exec;
};

struct DesktopEntry {
  std::string id; // without .desktop
  std::string idLower;
  std::string execBinLower;
  std::string desktopPath;
  std::string name;
  std::string nameLower;
  std::string icon;
  std::string iconLower;
  std::string exec;
  std::string startupWMClass;
  std::string path; // working dir
  bool terminal = false;
  bool noDisplay = false;
  std::vector<DesktopAction> actions;
};

struct ToplevelInfo {
  uint64_t id = 0;
  std::string appId;
  std::string title;
  bool activated = false;
  bool minimized = false;
  bool maximized = false;
  bool fullscreen = false;
  std::vector<wl_output *> outputs;

  // Cached title progress so we never re-parse unchanged titles every tick
  std::string cachedProgressTitle;
  ProgressInfo cachedTitleProgress;
  bool hasCachedTitleProgress = false;
};

struct TaskbarAppEntry {
  std::string appId;
  bool pinned = false;
  std::vector<std::shared_ptr<ToplevelInfo>> toplevels;
};

} // namespace ldock

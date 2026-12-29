#pragma once

#include <logical-ui/LogicalUI.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ldock {

using lui::AnimValue;
using lui::Color;
using lui::EasingType;
using lui::MaterialColors;
using lui::Rect;
using lui::Vec2;
using lui::evalCubicBezier;
using lui::evalEasing;

struct DockColors {
  Color colSubtext;
  Color colLayer0Base;
  Color colLayer0;
  Color colOnLayer0;
  Color colLayer0Border;
  Color colLayer1Base;
  Color colLayer1;
  Color colOnLayer1;
  Color colLayer1Hover;
  Color colLayer1Active;
  Color colLayer2Base;
  Color colLayer2;
  Color colPrimary;
  Color colPrimaryHover;
  Color colPrimaryActive;
  Color colSecondaryContainer;
  Color colOnSecondaryContainer;
  Color colOnSurfaceVariant;
  Color colTooltip;
  Color colOnTooltip;
  Color colShadow;
  Color colOutlineVariant;
};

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

  // Persistent folder popup settings (never reset across opens, restarts, or
  // external config saves)
  bool folderSortByDate = true;
  bool folderGridMode = true;
  bool folderShowHidden = false;

  // Appearance fields read from config.json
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

struct DockTheme {
  MaterialColors m3;
  DockColors colors;

  double roundingVerySmall = 8.0;
  double roundingSmall = 12.0;
  double roundingNormal = 17.0;
  double roundingLarge = 23.0;
  double roundingFull = 9999.0;
  double windowRounding = 18.0;

  double elevationMargin = 10.0;
  double hyprlandGapsOut = 5.0;

  double fontSmallest = 10.0;
  double fontSmaller = 12.0;
  double fontSmall = 15.0;
  double fontNormal = 16.0;
  double fontLarger = 19.0;

  std::string fontMain = "Google Sans Flex";
  std::string fontIconMaterial = "Material Symbols Rounded";

  void recomputeColors(const DockConfig &cfg, double wallpaperVibrancy = 0.3) {
    m3.darkmode = (m3.m3background.hslLightness() < 0.5);

    double autoBgTrans =
        std::max(0.0,
                 std::min(0.22, 0.5768 * wallpaperVibrancy * wallpaperVibrancy -
                                    0.759 * wallpaperVibrancy + 0.2896)) -
        0.12 * (m3.darkmode ? 0.0 : 1.0);
    autoBgTrans = Color::clamp01(autoBgTrans);
    double autoContentTrans = 0.9;

    double bgTrans = cfg.transparencyEnable ? (cfg.transparencyAutomatic
                                                   ? autoBgTrans
                                                   : cfg.backgroundTransparency)
                                            : 0.0;
    double contentTrans =
        cfg.transparencyAutomatic ? autoContentTrans : cfg.contentTransparency;

    colors.colSubtext = m3.m3outline;
    colors.colLayer0Base = Color::mix(m3.m3background, m3.m3primary,
                                      cfg.extraBackgroundTint ? 0.99 : 1.0);
    colors.colLayer0 = Color::transparentize(colors.colLayer0Base, bgTrans);
    colors.colOnLayer0 = m3.m3onBackground;
    colors.colLayer0Border =
        Color::mix(m3.m3outlineVariant, colors.colLayer0, 0.4);

    colors.colLayer1Base = m3.m3surfaceContainerLow;
    colors.colLayer1 = Color::solveOverlayColor(
        colors.colLayer0Base, colors.colLayer1Base, 1.0 - contentTrans);
    colors.colOnLayer1 = m3.m3onSurfaceVariant;
    colors.colLayer1Hover = Color::transparentize(
        Color::mix(colors.colLayer1, colors.colOnLayer1, 0.92), contentTrans);
    colors.colLayer1Active = Color::transparentize(
        Color::mix(colors.colLayer1, colors.colOnLayer1, 0.85), contentTrans);

    colors.colLayer2Base = m3.m3surfaceContainer;
    colors.colLayer2 = Color::solveOverlayColor(
        colors.colLayer1Base, colors.colLayer2Base, 1.0 - contentTrans);

    colors.colPrimary = m3.m3primary;
    colors.colPrimaryHover =
        Color::mix(colors.colPrimary, colors.colLayer1Hover, 0.87);
    colors.colPrimaryActive =
        Color::mix(colors.colPrimary, colors.colLayer1Active, 0.7);

    colors.colSecondaryContainer = m3.m3secondaryContainer;
    colors.colOnSecondaryContainer = m3.m3onSecondaryContainer;
    colors.colOnSurfaceVariant = m3.m3onSurfaceVariant;

    colors.colTooltip = m3.m3inverseSurface;
    colors.colOnTooltip = m3.m3inverseOnSurface;
    colors.colShadow = Color::transparentize(m3.m3shadow, 0.7);
    colors.colOutlineVariant = m3.m3outlineVariant;

    fontMain = cfg.fontMain.empty() ? "Google Sans Flex" : cfg.fontMain;
  }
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
  uint64_t id = 0; // unique internal handle id
  void *wlrHandle = nullptr;
  std::string appId;
  std::string title;
  bool activated = false;
  bool minimized = false;
  bool maximized = false;
  bool fullscreen = false;
  std::vector<void *> outputs;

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

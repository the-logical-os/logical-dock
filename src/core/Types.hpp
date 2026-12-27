#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ldock {

struct Vec2 {
  double x = 0.0;
  double y = 0.0;
};

struct Rect {
  double x = 0.0;
  double y = 0.0;
  double w = 0.0;
  double h = 0.0;

  bool contains(double px, double py) const {
    return px >= x && px <= (x + w) && py >= y && py <= (y + h);
  }
};

struct Color {
  double r = 0.0;
  double g = 0.0;
  double b = 0.0;
  double a = 1.0;

  static Color fromHex(const std::string &hex, double alpha = 1.0) {
    size_t off0 = (!hex.empty() && hex[0] == '#') ? 1 : 0;
    size_t len = hex.size() - off0;
    auto hexByte = [&](size_t off) -> double {
      if (off + 2 > hex.size())
        return 0.0;
      unsigned int v = 0;
      for (int i = 0; i < 2; ++i) {
        char c = hex[off + i];
        v <<= 4;
        if (c >= '0' && c <= '9')
          v |= static_cast<unsigned int>(c - '0');
        else if (c >= 'a' && c <= 'f')
          v |= static_cast<unsigned int>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
          v |= static_cast<unsigned int>(c - 'A' + 10);
      }
      return v / 255.0;
    };
    if (len == 6) {
      return {hexByte(off0), hexByte(off0 + 2), hexByte(off0 + 4), alpha};
    } else if (len == 8) {
      return {hexByte(off0 + 2), hexByte(off0 + 4), hexByte(off0 + 6),
              hexByte(off0) * alpha};
    }
    return {0, 0, 0, alpha};
  }

  static double clamp01(double v) { return std::min(1.0, std::max(0.0, v)); }

  static Color mix(const Color &c1, const Color &c2, double pct = 0.5) {
    return {
        pct * c1.r + (1.0 - pct) * c2.r,
        pct * c1.g + (1.0 - pct) * c2.g,
        pct * c1.b + (1.0 - pct) * c2.b,
        pct * c1.a + (1.0 - pct) * c2.a,
    };
  }

  static Color transparentize(const Color &c, double percentage = 1.0) {
    return {c.r, c.g, c.b, c.a * clamp01(1.0 - percentage)};
  }

  static Color solveOverlayColor(const Color &baseColor,
                                 const Color &targetColor,
                                 double overlayOpacity) {
    if (overlayOpacity <= 0.0001)
      return {targetColor.r, targetColor.g, targetColor.b, 0.0};
    double invA = 1.0 - overlayOpacity;
    double rr = (targetColor.r - baseColor.r * invA) / overlayOpacity;
    double gg = (targetColor.g - baseColor.g * invA) / overlayOpacity;
    double bb = (targetColor.b - baseColor.b * invA) / overlayOpacity;
    return {clamp01(rr), clamp01(gg), clamp01(bb), overlayOpacity};
  }

  double hslLightness() const {
    double mx = std::max({r, g, b});
    double mn = std::min({r, g, b});
    return (mx + mn) * 0.5;
  }

  double hslSaturation() const {
    double mx = std::max({r, g, b});
    double mn = std::min({r, g, b});
    double d = mx - mn;
    if (d < 1e-6)
      return 0.0;
    double l = (mx + mn) * 0.5;
    return l > 0.5 ? d / (2.0 - mx - mn) : d / (mx + mn);
  }

  Color withAlpha(double newAlpha) const { return {r, g, b, newAlpha}; }
};

enum class EasingType {
  Linear,
  OutCubic,
  InCubic,
  OutQuad,
  InQuad,
  InOutQuad,
  InOutSine,
  InBack,
  ExpressiveEffects, // [0.34, 0.80, 0.34, 1.00]
  EmphasizedDecel    // [0.05, 0.70, 0.10, 1.00]
};

inline double evalCubicBezier(double t, double x1, double y1, double x2,
                              double y2) {
  if (t <= 0.0)
    return 0.0;
  if (t >= 1.0)
    return 1.0;
  auto sampleX = [&](double u) {
    double inv = 1.0 - u;
    return 3.0 * inv * inv * u * x1 + 3.0 * inv * u * u * x2 + u * u * u;
  };
  auto sampleDX = [&](double u) {
    double inv = 1.0 - u;
    return 3.0 * inv * inv * x1 + 6.0 * inv * u * (x2 - x1) +
           3.0 * u * u * (1.0 - x2);
  };
  auto sampleY = [&](double u) {
    double inv = 1.0 - u;
    return 3.0 * inv * inv * u * y1 + 3.0 * inv * u * u * y2 + u * u * u;
  };

  double u = t;
  for (int i = 0; i < 8; ++i) {
    double err = sampleX(u) - t;
    if (std::abs(err) < 1e-5)
      break;
    double d = sampleDX(u);
    if (std::abs(d) < 1e-6)
      break;
    u = std::min(1.0, std::max(0.0, u - err / d));
  }
  return sampleY(u);
}

inline double evalEasing(EasingType type, double t) {
  t = std::min(1.0, std::max(0.0, t));
  switch (type) {
  case EasingType::Linear:
    return t;
  case EasingType::OutCubic: {
    double u = 1.0 - t;
    return 1.0 - u * u * u;
  }
  case EasingType::InCubic:
    return t * t * t;
  case EasingType::OutQuad: {
    double u = 1.0 - t;
    return 1.0 - u * u;
  }
  case EasingType::InQuad:
    return t * t;
  case EasingType::InOutQuad: {
    double u = -2.0 * t + 2.0;
    return t < 0.5 ? 2.0 * t * t : 1.0 - (u * u) * 0.5;
  }
  case EasingType::InOutSine:
    return -(std::cos(3.14159265358979323846 * t) - 1.0) * 0.5;
  case EasingType::InBack: {
    const double c1 = 1.70158;
    const double c3 = c1 + 1.0;
    return c3 * t * t * t - c1 * t * t;
  }
  case EasingType::ExpressiveEffects:
    return evalCubicBezier(t, 0.34, 0.80, 0.34, 1.00);
  case EasingType::EmphasizedDecel:
    return evalCubicBezier(t, 0.05, 0.70, 0.10, 1.00);
  }
  return t;
}

class AnimValue {
public:
  AnimValue() = default;
  explicit AnimValue(double initial)
      : value_(initial), start_(initial), target_(initial) {}

  void setImmediate(double v) {
    value_ = start_ = target_ = v;
    running_ = false;
  }

  void animateTo(double target, double durationMs, EasingType easing,
                 uint64_t nowMs, double delayMs = 0.0) {
    if (std::abs(target - target_) < 1e-4 &&
        (running_ || std::abs(value_ - target) < 1e-4)) {
      return;
    }
    start_ = value_;
    target_ = target;
    durationMs_ = std::max(1.0, durationMs);
    easing_ = easing;
    startMs_ = nowMs + static_cast<uint64_t>(std::max(0.0, delayMs));
    running_ = true;
    if (std::abs(target_ - start_) < 1e-4 && delayMs <= 0.0) {
      value_ = target_;
      running_ = false;
    }
  }

  void animateFromTo(double from, double to, double durationMs,
                     EasingType easing, uint64_t nowMs, double delayMs = 0.0) {
    value_ = start_ = from;
    target_ = to;
    durationMs_ = std::max(1.0, durationMs);
    easing_ = easing;
    startMs_ = nowMs + static_cast<uint64_t>(std::max(0.0, delayMs));
    running_ = true;
  }

  bool update(uint64_t nowMs) {
    if (!running_)
      return false;
    if (nowMs < startMs_)
      return true; // still in delay
    double elapsed = static_cast<double>(nowMs - startMs_);
    double t = elapsed / durationMs_;
    if (t >= 1.0) {
      bool changed = std::abs(value_ - target_) > 1e-6;
      value_ = target_;
      running_ = false;
      return changed;
    }
    double k = evalEasing(easing_, t);
    value_ = start_ + (target_ - start_) * k;
    return true;
  }

  double value() const { return value_; }
  double target() const { return target_; }
  bool running() const { return running_; }

private:
  double value_ = 0.0;
  double start_ = 0.0;
  double target_ = 0.0;
  double durationMs_ = 160.0;
  uint64_t startMs_ = 0;
  EasingType easing_ = EasingType::OutCubic;
  bool running_ = false;
};

struct MaterialColors {
  bool darkmode = true;
  Color m3background = Color::fromHex("#141313");
  Color m3onBackground = Color::fromHex("#e6e1e1");
  Color m3surfaceContainerLow = Color::fromHex("#1c1b1c");
  Color m3surfaceContainer = Color::fromHex("#201f20");
  Color m3onSurface = Color::fromHex("#e6e1e1");
  Color m3onSurfaceVariant = Color::fromHex("#cbc5ca");
  Color m3inverseSurface = Color::fromHex("#e6e1e1");
  Color m3inverseOnSurface = Color::fromHex("#313030");
  Color m3outline = Color::fromHex("#948f94");
  Color m3outlineVariant = Color::fromHex("#49464a");
  Color m3shadow = Color::fromHex("#000000");
  Color m3primary = Color::fromHex("#cbc4cb");
  Color m3onPrimary = Color::fromHex("#322f34");
  Color m3secondaryContainer = Color::fromHex("#4d4b4d");
  Color m3onSecondaryContainer = Color::fromHex("#ece6e9");
  Color m3error = Color::fromHex("#ffb4ab");
  Color m3onError = Color::fromHex("#690005");
};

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

#include "core/ConfigManager.hpp"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sys/inotify.h>
#include <unistd.h>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace ldock {

std::string ConfigManager::homeDir() {
  const char *h = std::getenv("HOME");
  return h ? std::string(h) : "/tmp";
}

std::string ConfigManager::configDir() {
  const char *xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg && *xdg)
    return std::string(xdg);
  return homeDir() + "/.config";
}

std::string ConfigManager::stateDir() {
  const char *xdg = std::getenv("XDG_STATE_HOME");
  if (xdg && *xdg)
    return std::string(xdg);
  return homeDir() + "/.local/state";
}

ConfigManager::ConfigManager() {
  logicalDirPath_ = configDir() + "/logical";
  systemFilePath_ = logicalDirPath_ + "/system.json";
  configFilePath_ = logicalDirPath_ + "/dock.json";

  std::string logicalColors = stateDir() + "/logical/colors.json";
  std::string usrColors = stateDir() + "/user/generated/colors.json";
  std::string qsColors = stateDir() + "/quickshell/user/generated/colors.json";
  if (fs::exists(logicalColors)) {
    colorsFilePath_ = logicalColors;
  } else if (fs::exists(usrColors)) {
    colorsFilePath_ = usrColors;
  } else if (fs::exists(qsColors)) {
    colorsFilePath_ = qsColors;
  } else {
    colorsFilePath_ = logicalColors;
  }
  colorsDirPath_ = fs::path(colorsFilePath_).parent_path().string();
}

ConfigManager::~ConfigManager() {
  if (savePending_) {
    saveNow();
  }
  if (inotifyFd_ >= 0) {
    close(inotifyFd_);
    inotifyFd_ = -1;
  }
}

bool ConfigManager::init() {
  std::error_code ec;
  fs::create_directories(logicalDirPath_, ec);

  reloadConfig();
  if (!fs::exists(configFilePath_, ec)) {
    saveNow();
  }
  reloadTheme();
  setupWatches();
  return true;
}

void ConfigManager::setupWatches() {
  inotifyFd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (inotifyFd_ < 0)
    return;

  if (fs::exists(logicalDirPath_)) {
    wdLogicalDir_ = inotify_add_watch(inotifyFd_, logicalDirPath_.c_str(),
                                      IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
  }
  if (fs::exists(colorsDirPath_)) {
    wdColorsDir_ = inotify_add_watch(inotifyFd_, colorsDirPath_.c_str(),
                                     IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
  }
}

void ConfigManager::processInotifyEvents() {
  if (inotifyFd_ < 0)
    return;
  char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
  uint64_t nowSet = 0;
  while (true) {
    ssize_t len = read(inotifyFd_, buf, sizeof(buf));
    if (len <= 0)
      break;
    for (char *ptr = buf; ptr < buf + len;) {
      auto *ev = reinterpret_cast<struct inotify_event *>(ptr);
      if (ev->len > 0) {
        std::string_view name(ev->name);
        if (ev->wd == wdLogicalDir_ && name == "dock.json") {
          if (!suppressReload_) {
            reloadPending_ = true;
            reloadAtMs_ = nowSet;
          }
          suppressReload_ = false;
        } else if (ev->wd == wdLogicalDir_ && name == "system.json") {
          reloadPending_ = true;
          reloadAtMs_ = nowSet;
        } else if (ev->wd == wdColorsDir_ && name == "colors.json") {
          themeReloadPending_ = true;
          themeReloadAtMs_ = nowSet;
        }
      }
      ptr += sizeof(struct inotify_event) + ev->len;
    }
  }
}

uint64_t ConfigManager::nextWakeupMs(uint64_t nowMs) const {
  uint64_t waitMs = std::numeric_limits<uint64_t>::max();
  if (savePending_) {
    uint64_t rem = (saveAtMs_ <= nowMs) ? 0 : (saveAtMs_ - nowMs);
    waitMs = std::min(waitMs, rem);
  }
  if (reloadPending_) {
    uint64_t rem =
        (reloadAtMs_ == 0 || reloadAtMs_ <= nowMs) ? 0 : (reloadAtMs_ - nowMs);
    waitMs = std::min(waitMs, rem);
  }
  if (themeReloadPending_) {
    uint64_t rem = (themeReloadAtMs_ == 0 || themeReloadAtMs_ <= nowMs)
                       ? 0
                       : (themeReloadAtMs_ - nowMs);
    waitMs = std::min(waitMs, rem);
  }
  return waitMs;
}

void ConfigManager::tick(uint64_t nowMs) {
  if (savePending_ && nowMs >= saveAtMs_) {
    savePending_ = false;
    saveNow();
  }
  if (reloadPending_) {
    if (reloadAtMs_ == 0) {
      reloadAtMs_ = nowMs + 50;
    } else if (nowMs >= reloadAtMs_) {
      reloadPending_ = false;
      reloadAtMs_ = 0;
      reloadConfig();
      if (onConfigChanged)
        onConfigChanged();
    }
  }
  if (themeReloadPending_) {
    if (themeReloadAtMs_ == 0) {
      themeReloadAtMs_ = nowMs + 40;
    } else if (nowMs >= themeReloadAtMs_) {
      themeReloadPending_ = false;
      themeReloadAtMs_ = 0;
      reloadTheme();
      if (onThemeChanged)
        onThemeChanged();
    }
  }
}

void ConfigManager::scheduleSave(uint64_t nowMs) {
  savePending_ = true;
  saveAtMs_ = nowMs + 50;
}

void ConfigManager::loadSharedAppearance() {
  std::ifstream ifs(systemFilePath_);
  if (!ifs.is_open())
    return;
  try {
    json j = json::parse(ifs);
    if (j.contains("appearance") && j["appearance"].is_object()) {
      const auto &app = j["appearance"];
      config_.extraBackgroundTint =
          app.value("extraBackgroundTint", config_.extraBackgroundTint);
      if (app.contains("fonts") && app["fonts"].is_object()) {
        config_.fontMain = app["fonts"].value("main", config_.fontMain);
        config_.fontNumbers =
            app["fonts"].value("numbers", config_.fontNumbers);
      }
      if (app.contains("transparency") && app["transparency"].is_object()) {
        const auto &tr = app["transparency"];
        config_.transparencyEnable =
            tr.value("enable", config_.transparencyEnable);
        config_.transparencyAutomatic =
            tr.value("automatic", config_.transparencyAutomatic);
        config_.backgroundTransparency =
            tr.value("backgroundTransparency", config_.backgroundTransparency);
        config_.contentTransparency =
            tr.value("contentTransparency", config_.contentTransparency);
      }
    }
  } catch (...) {
  }
}

void ConfigManager::reloadConfig() {
  loadSharedAppearance();
  std::ifstream ifs(configFilePath_);
  if (!ifs.is_open()) {
    theme_.recomputeColors(config_);
    return;
  }

  try {
    json d = json::parse(ifs);
    if (d.is_object()) {
      config_.enable = d.value("enable", config_.enable);
      config_.monochromeIcons =
          d.value("monochromeIcons", config_.monochromeIcons);
      config_.squircleTiles = d.value("squircleTiles", config_.squircleTiles);
      config_.searchStyle = d.value("searchStyle", config_.searchStyle);
      config_.height =
          std::clamp(d.value("height", config_.height), 42.0, 96.0);
      config_.hoverRegionHeight =
          d.value("hoverRegionHeight", config_.hoverRegionHeight);
      config_.pinnedOnStartup =
          d.value("pinnedOnStartup", config_.pinnedOnStartup);
      config_.hoverToReveal = d.value("hoverToReveal", config_.hoverToReveal);
      config_.hideWhenFullscreen =
          d.value("hideWhenFullscreen", config_.hideWhenFullscreen);

      config_.folderSortByDate =
          d.value("folderSortByDate", config_.folderSortByDate);
      config_.folderGridMode =
          d.value("folderGridMode", config_.folderGridMode);
      config_.folderShowHidden =
          d.value("folderShowHidden", config_.folderShowHidden);

      if (d.contains("pinnedApps") && d["pinnedApps"].is_array()) {
        config_.pinnedApps.clear();
        for (const auto &item : d["pinnedApps"]) {
          if (item.is_string())
            config_.pinnedApps.push_back(item.get<std::string>());
        }
      }
      if (d.contains("ignoredAppRegexes") &&
          d["ignoredAppRegexes"].is_array()) {
        config_.ignoredAppRegexes.clear();
        for (const auto &item : d["ignoredAppRegexes"]) {
          if (item.is_string())
            config_.ignoredAppRegexes.push_back(item.get<std::string>());
        }
      }
    }
  } catch (const std::exception &e) {
    std::cerr << "[ConfigManager] Failed to parse dock.json: " << e.what()
              << "\n";
  }

  theme_.recomputeColors(config_);
}

void ConfigManager::saveNow() {
  json dockObj = json::object();
  {
    std::ifstream ifs(configFilePath_);
    if (ifs.is_open()) {
      try {
        json parsed = json::parse(ifs);
        if (parsed.is_object())
          dockObj = std::move(parsed);
      } catch (...) {
      }
    }
  }

  dockObj["enable"] = config_.enable;
  dockObj["monochromeIcons"] = config_.monochromeIcons;
  dockObj["squircleTiles"] = config_.squircleTiles;
  dockObj["searchStyle"] = config_.searchStyle;
  dockObj["height"] = config_.height;
  dockObj["hoverRegionHeight"] = config_.hoverRegionHeight;
  dockObj["pinnedOnStartup"] = config_.pinnedOnStartup;
  dockObj["hoverToReveal"] = config_.hoverToReveal;
  dockObj["hideWhenFullscreen"] = config_.hideWhenFullscreen;
  dockObj["pinnedApps"] = config_.pinnedApps;
  dockObj["ignoredAppRegexes"] = config_.ignoredAppRegexes;
  dockObj["folderSortByDate"] = config_.folderSortByDate;
  dockObj["folderGridMode"] = config_.folderGridMode;
  dockObj["folderShowHidden"] = config_.folderShowHidden;

  std::error_code ec;
  fs::create_directories(logicalDirPath_, ec);

  suppressReload_ = true;
  std::string tmpPath = configFilePath_ + ".tmp";
  {
    std::ofstream ofs(tmpPath, std::ios::trunc);
    if (ofs.is_open()) {
      ofs << dockObj.dump(4) << "\n";
    }
  }
  fs::rename(tmpPath, configFilePath_, ec);
}

void ConfigManager::updateThemeColor(const std::string &k,
                                     const std::string &hexVal) {
  Color c = Color::fromHex(hexVal);
  if (k == "background")
    theme_.m3.m3background = c;
  else if (k == "on_background")
    theme_.m3.m3onBackground = c;
  else if (k == "surface_container_low")
    theme_.m3.m3surfaceContainerLow = c;
  else if (k == "surface_container")
    theme_.m3.m3surfaceContainer = c;
  else if (k == "on_surface")
    theme_.m3.m3onSurface = c;
  else if (k == "on_surface_variant")
    theme_.m3.m3onSurfaceVariant = c;
  else if (k == "inverse_surface")
    theme_.m3.m3inverseSurface = c;
  else if (k == "inverse_on_surface")
    theme_.m3.m3inverseOnSurface = c;
  else if (k == "outline")
    theme_.m3.m3outline = c;
  else if (k == "outline_variant")
    theme_.m3.m3outlineVariant = c;
  else if (k == "shadow")
    theme_.m3.m3shadow = c;
  else if (k == "primary")
    theme_.m3.m3primary = c;
  else if (k == "on_primary")
    theme_.m3.m3onPrimary = c;
  else if (k == "secondary_container")
    theme_.m3.m3secondaryContainer = c;
  else if (k == "on_secondary_container")
    theme_.m3.m3onSecondaryContainer = c;
  else if (k == "error")
    theme_.m3.m3error = c;
  else if (k == "on_error")
    theme_.m3.m3onError = c;
}

void ConfigManager::reloadTheme() {
  std::ifstream ifs(colorsFilePath_);
  if (!ifs.is_open()) {
    std::string fallback = stateDir() + "/user/generated/colors.json";
    if (fallback != colorsFilePath_) {
      ifs.open(fallback);
    }
  }
  if (ifs.is_open()) {
    try {
      json j = json::parse(ifs);
      if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
          if (it.value().is_string()) {
            updateThemeColor(it.key(), it.value().get<std::string>());
          }
        }
      }
    } catch (const std::exception &e) {
      std::cerr << "[ConfigManager] Failed to parse colors.json: " << e.what()
                << "\n";
    }
  }
  theme_.recomputeColors(config_);
}

} // namespace ldock

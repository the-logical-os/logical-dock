#pragma once

#include <logical-core/ConfigWatcher.hpp>
#include "core/Types.hpp"
#include <cstdint>
#include <functional>
#include <string>

namespace ldock {

class ConfigManager {
public:
  ConfigManager();
  ~ConfigManager();

  bool init();
  int inotifyFd() const { return watcher_.fd(); }
  void processInotifyEvents();
  void tick(uint64_t nowMs);
  uint64_t nextWakeupMs(uint64_t nowMs) const;

  const DockConfig &config() const { return config_; }
  DockConfig &mutableConfig() { return config_; }
  const DockTheme &theme() const { return theme_; }

  void scheduleSave(uint64_t nowMs);
  void saveNow();
  void reloadConfig();
  void reloadTheme();

  std::function<void()> onConfigChanged;
  std::function<void()> onThemeChanged;

  static std::string homeDir();
  static std::string configDir();
  static std::string stateDir();

private:
  void setupWatches();
  void loadSharedAppearance();
  void updateThemeColor(const std::string &snakeKey, const std::string &hexVal);

  DockConfig config_;
  DockTheme theme_;

  std::string logicalDirPath_;
  std::string systemFilePath_;
  std::string configFilePath_;
  std::string colorsFilePath_;
  std::string colorsDirPath_;

  lcore::ConfigWatcher watcher_;
  int wdLogicalDir_ = -1;
  int wdColorsDir_ = -1;

  bool savePending_ = false;
  uint64_t saveAtMs_ = 0;
};

} // namespace ldock

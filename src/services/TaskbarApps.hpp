#pragma once

#include "core/ConfigManager.hpp"
#include "core/Types.hpp"
#include "services/IconTheme.hpp"

#include <functional>
#include <memory>
#include <regex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ldock {

class TaskbarApps {
public:
  TaskbarApps(ConfigManager &cfg, IconTheme &icons);

  void rebuild(const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels,
               uint64_t nowMs);

  // Full list including "apps" & "SEPARATOR"
  const std::vector<TaskbarAppEntry> &allApps() const { return allApps_; }
  // Filtered list without "apps" (used in DockApps strip)
  const std::vector<TaskbarAppEntry> &dockEntries() const {
    return dockEntries_;
  }

  static bool isFolder(const std::string &appId);
  static std::string folderPathForId(const std::string &appId);
  static std::string folderNameForPath(const std::string &folderPath);
  static std::string normalizeId(const std::string &appId);

  std::string folderIconName(const std::string &folderPath);

  bool isPinned(const std::string &appId) const;
  void togglePin(const std::string &appId, uint64_t nowMs);
  void unpinApp(const std::string &appId, uint64_t nowMs);
  void pinFolder(const std::string &folderPath, int insertIndex,
                 uint64_t nowMs);
  bool reorderDockEntry(int fromDockIdx, int toDockIdx, uint64_t nowMs);

  void reloadUserDirs();

private:
  std::string pickExistingIcon(const std::vector<std::string> &candidates,
                               const std::string &fallback);
  std::string probeCustomFolderIcon(const std::string &cleanPath);

  ConfigManager &cfg_;
  IconTheme &icons_;

  std::vector<TaskbarAppEntry> allApps_;
  std::vector<TaskbarAppEntry> dockEntries_;

  std::unordered_map<std::string, std::vector<std::string>> userDirsMap_;
  std::unordered_map<std::string, std::string> probedFolderIcons_;

  std::vector<std::string> cachedIgnoredPatterns_;
  std::vector<std::regex> cachedIgnoredRegexes_;
};

} // namespace ldock

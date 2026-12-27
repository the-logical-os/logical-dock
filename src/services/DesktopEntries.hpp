#pragma once

#include "core/Types.hpp"
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ldock {

class DesktopEntries {
public:
  DesktopEntries();

  void reload();
  void clearIconCache();
  std::shared_ptr<const DesktopEntry> byId(const std::string &id) const;
  std::shared_ptr<const DesktopEntry>
  heuristicLookup(const std::string &appId) const;
  const std::vector<std::shared_ptr<DesktopEntry>> &all() const {
    return entries_;
  }

  std::string
  guessIcon(const std::string &appId,
            const std::function<bool(const std::string &)> &iconExists) const;

  static void executeCommand(const std::string &execLine,
                             const std::string &workingDir = "",
                             const std::string &iconName = "",
                             const std::string &displayName = "",
                             const std::string &desktopPath = "");
  static void execDetached(const std::vector<std::string> &args);
  static void execShell(const std::string &cmd);

  static std::string toLower(const std::string &s);
  static std::string toTitleCase(const std::string &s);

private:
  void scanDirectory(const std::string &dirPath);
  std::shared_ptr<DesktopEntry> parseDesktopFile(const std::string &filePath,
                                                 const std::string &desktopId);

  std::vector<std::shared_ptr<DesktopEntry>> entries_;
  std::unordered_map<std::string, std::shared_ptr<DesktopEntry>> byIdLower_;
  std::unordered_map<std::string, std::shared_ptr<DesktopEntry>>
      byWmClassLower_;

  mutable std::unordered_map<std::string, std::shared_ptr<const DesktopEntry>>
      heuristicCache_;
  mutable std::unordered_map<std::string, std::string> guessIconCache_;
};

} // namespace ldock

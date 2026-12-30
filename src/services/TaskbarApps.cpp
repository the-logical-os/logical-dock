#include "services/TaskbarApps.hpp"
#include "services/DesktopEntries.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <regex>

namespace fs = std::filesystem;

namespace ldock {

static std::string normalizePath(const std::string &path) {
  if (path.empty())
    return "";
  std::string p = path;
  if (p.rfind("file://", 0) == 0)
    p = p.substr(7);
  while (p.size() > 1 && p.back() == '/')
    p.pop_back();
  return p;
}

static std::string urlDecode(const std::string &in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '\0')
      return {};
    if (in[i] == '%' && i + 2 < in.size()) {
      auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9')
          return c - '0';
        if (c >= 'a' && c <= 'f')
          return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
          return c - 'A' + 10;
        return -1;
      };
      int h = hexVal(in[i + 1]);
      int l = hexVal(in[i + 2]);
      if (h >= 0 && l >= 0) {
        unsigned char byte = static_cast<unsigned char>((h << 4) | l);
        if (byte == 0)
          return {};
        out.push_back(static_cast<char>(byte));
        i += 2;
        continue;
      }
    }
    out.push_back(in[i]);
  }
  return out;
}

TaskbarApps::TaskbarApps(ConfigManager &cfg, IconTheme &icons)
    : cfg_(cfg), icons_(icons) {
  reloadUserDirs();
}

static std::vector<std::string> candidatesForXdgKey(const std::string &key) {
  if (key == "DESKTOP")
    return {"user-desktop", "folder-desktop", "desktop"};
  if (key == "DOWNLOAD" || key == "DOWNLOADS")
    return {"folder-download", "folder-downloads"};
  if (key == "DOCUMENTS")
    return {"folder-documents", "folder-document"};
  if (key == "MUSIC")
    return {"folder-music", "folder-sound", "library-music"};
  if (key == "PICTURES")
    return {"folder-pictures", "folder-picture", "folder-images",
            "folder-image"};
  if (key == "VIDEOS")
    return {"folder-videos", "folder-video"};
  if (key == "PUBLICSHARE")
    return {"folder-publicshare", "folder-public"};
  if (key == "TEMPLATES")
    return {"folder-templates", "folder-template"};
  if (key == "PROJECTS")
    return {"folder-projects", "folder-development", "folder-git"};
  return {"folder-" + DesktopEntries::toLower(key)};
}

void TaskbarApps::reloadUserDirs() {
  userDirsMap_.clear();
  std::string home = normalizePath(ConfigManager::homeDir());
  std::string file = ConfigManager::configDir() + "/user-dirs.dirs";
  std::ifstream ifs(file);
  if (!ifs.is_open())
    return;

  std::string line;
  while (std::getline(ifs, line)) {
    size_t a = 0;
    while (a < line.size() && std::isspace(static_cast<unsigned char>(line[a])))
      ++a;
    size_t b = line.size();
    while (b > a && std::isspace(static_cast<unsigned char>(line[b - 1])))
      --b;
    if (b <= a || line[a] == '#')
      continue;

    std::string trimmed = line.substr(a, b - a);
    if (trimmed.rfind("XDG_", 0) != 0)
      continue;
    size_t eq = trimmed.find('=');
    if (eq == std::string::npos)
      continue;

    std::string lhs = trimmed.substr(0, eq);
    while (!lhs.empty() && std::isspace(static_cast<unsigned char>(lhs.back())))
      lhs.pop_back();
    if (lhs.size() <= 8 || lhs.compare(lhs.size() - 4, 4, "_DIR") != 0)
      continue;
    std::string key = lhs.substr(4, lhs.size() - 8);

    std::string dirPath = trimmed.substr(eq + 1);
    size_t da = 0;
    while (da < dirPath.size() &&
           std::isspace(static_cast<unsigned char>(dirPath[da])))
      ++da;
    size_t db = dirPath.size();
    while (db > da && std::isspace(static_cast<unsigned char>(dirPath[db - 1])))
      --db;
    if (db > da && dirPath[da] == '"' && dirPath[db - 1] == '"') {
      ++da;
      if (db > da)
        --db;
    }
    dirPath = dirPath.substr(da, db - da);

    if (dirPath.rfind("$HOME", 0) == 0) {
      dirPath = home + dirPath.substr(5);
    } else if (dirPath.rfind("${HOME}", 0) == 0) {
      dirPath = home + dirPath.substr(7);
    }
    dirPath = normalizePath(dirPath);
    if (!dirPath.empty() && dirPath != home) {
      userDirsMap_[dirPath] = candidatesForXdgKey(key);
    }
  }
}

std::string
TaskbarApps::pickExistingIcon(const std::vector<std::string> &candidates,
                              const std::string &fallback) {
  for (const auto &c : candidates) {
    if (c.empty())
      continue;
    if (c[0] == '/' || c.rfind("file://", 0) == 0)
      return c;
    if (icons_.iconExists(c))
      return c;
  }
  return fallback.empty() ? "folder" : fallback;
}

std::string TaskbarApps::probeCustomFolderIcon(const std::string &cleanPath) {
  std::string dotDir = cleanPath + "/.directory";
  std::error_code ec;
  if (fs::exists(dotDir, ec) && fs::is_regular_file(dotDir, ec)) {
    std::ifstream ifs(dotDir);
    std::string line;
    bool inDe = false;
    while (std::getline(ifs, line)) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      if (line == "[Desktop Entry]") {
        inDe = true;
        continue;
      }
      if (!line.empty() && line[0] == '[') {
        inDe = false;
        continue;
      }
      if (inDe && line.rfind("Icon=", 0) == 0) {
        std::string ic = line.substr(5);
        if (!ic.empty() && icons_.iconExists(ic))
          return ic;
      }
    }
  }
  return "";
}

std::string TaskbarApps::folderIconName(const std::string &folderPath) {
  std::string p = normalizePath(folderPath);
  if (p.empty())
    return "folder";
  if (p == "/")
    return pickExistingIcon({"folder-root", "drive-harddisk"}, "folder");

  std::string home = normalizePath(ConfigManager::homeDir());
  if (!home.empty() && p == home)
    return pickExistingIcon({"user-home", "folder-home"}, "folder");

  if (auto it = userDirsMap_.find(p); it != userDirsMap_.end()) {
    return pickExistingIcon(it->second, "folder");
  }

  if (!home.empty()) {
    if (p == home + "/Downloads")
      return pickExistingIcon({"folder-download", "folder-downloads"},
                              "folder");
    if (p == home + "/Documents")
      return pickExistingIcon({"folder-documents", "folder-document"},
                              "folder");
    if (p == home + "/Music")
      return pickExistingIcon({"folder-music", "folder-sound", "library-music"},
                              "folder");
    if (p == home + "/Pictures")
      return pickExistingIcon(
          {"folder-pictures", "folder-picture", "folder-images"}, "folder");
    if (p == home + "/Videos")
      return pickExistingIcon({"folder-videos", "folder-video"}, "folder");
    if (p == home + "/Desktop")
      return pickExistingIcon({"user-desktop", "folder-desktop"}, "folder");
    if (p == home + "/Public")
      return pickExistingIcon({"folder-publicshare", "folder-public"},
                              "folder");
    if (p == home + "/Templates")
      return pickExistingIcon({"folder-templates", "folder-template"},
                              "folder");
    if (p == home + "/Projects")
      return pickExistingIcon(
          {"folder-projects", "folder-development", "folder-git"}, "folder");
    if (p == home + "/.local/share/Trash" ||
        p == home + "/.local/share/Trash/files") {
      return pickExistingIcon({"user-trash", "folder-trash"}, "folder");
    }
  }

  if (auto it = probedFolderIcons_.find(p); it != probedFolderIcons_.end()) {
    return it->second.empty() ? "folder" : it->second;
  }
  std::string probed = probeCustomFolderIcon(p);
  probedFolderIcons_[p] = probed;
  return probed.empty() ? "folder" : probed;
}

bool TaskbarApps::isFolder(const std::string &appId) {
  return appId.rfind("folder:", 0) == 0;
}

std::string TaskbarApps::folderPathForId(const std::string &appId) {
  if (!isFolder(appId))
    return "";
  std::string p = appId.substr(7);
  while (p.size() > 1 && p.back() == '/')
    p.pop_back();
  return p;
}

std::string TaskbarApps::folderNameForPath(const std::string &folderPath) {
  if (folderPath == "/")
    return "/";
  std::string p = normalizePath(folderPath);
  if (p.empty())
    return "";
  return fs::path(p).filename().string();
}

std::string TaskbarApps::normalizeId(const std::string &appId) {
  if (appId.empty())
    return "";
  if (isFolder(appId))
    return "folder:" + folderPathForId(appId);
  return DesktopEntries::toLower(appId);
}

bool TaskbarApps::isPinned(const std::string &appId) const {
  if (appId.empty() || appId == "SEPARATOR")
    return false;
  if (DesktopEntries::toLower(appId) == "apps")
    return true;
  std::string norm = normalizeId(appId);
  for (const auto &p : cfg_.config().pinnedApps) {
    if (normalizeId(p) == norm)
      return true;
  }
  return false;
}

void TaskbarApps::togglePin(const std::string &appId, uint64_t nowMs) {
  if (appId.empty() || appId == "SEPARATOR" ||
      DesktopEntries::toLower(appId) == "apps")
    return;
  std::string clean = normalizeId(appId);
  auto &pinned = cfg_.mutableConfig().pinnedApps;
  std::vector<std::string> next;
  bool found = false;
  for (const auto &x : pinned) {
    std::string nx = normalizeId(x);
    if (nx == clean) {
      found = true;
    } else if (!nx.empty()) {
      next.push_back(nx);
    }
  }
  if (!found)
    next.push_back(clean);
  pinned = std::move(next);
  cfg_.scheduleSave(nowMs);
}

void TaskbarApps::unpinApp(const std::string &appId, uint64_t nowMs) {
  if (appId.empty() || appId == "SEPARATOR" ||
      DesktopEntries::toLower(appId) == "apps")
    return;
  std::string clean = normalizeId(appId);
  auto &pinned = cfg_.mutableConfig().pinnedApps;
  std::vector<std::string> next;
  for (const auto &x : pinned) {
    std::string nx = normalizeId(x);
    if (!nx.empty() && nx != clean)
      next.push_back(nx);
  }
  pinned = std::move(next);
  cfg_.scheduleSave(nowMs);
}

void TaskbarApps::pinFolder(const std::string &folderPath, int insertIndex,
                            uint64_t nowMs) {
  std::string clean = normalizePath(urlDecode(folderPath));
  if (clean.empty())
    return;
  std::string folderId = "folder:" + clean;

  auto &pinned = cfg_.mutableConfig().pinnedApps;
  std::vector<std::string> next;
  for (const auto &x : pinned) {
    std::string nx = normalizeId(x);
    if (!nx.empty())
      next.push_back(nx);
  }
  if (std::find(next.begin(), next.end(), "apps") == next.end()) {
    next.insert(next.begin(), "apps");
  }

  auto existingIt = std::find(next.begin(), next.end(), folderId);
  if (insertIndex >= 0) {
    // Convert dockEntries index (which excludes "apps") to pinned index (which
    // includes "apps")
    int targetIdx = insertIndex;
    if (targetIdx < static_cast<int>(dockEntries_.size())) {
      std::string targetId = normalizeId(dockEntries_[targetIdx].appId);
      auto it = std::find(next.begin(), next.end(), targetId);
      targetIdx = (it != next.end()) ? static_cast<int>(it - next.begin())
                                     : static_cast<int>(next.size());
    } else {
      targetIdx = static_cast<int>(next.size());
    }
    if (existingIt != next.end()) {
      int existingIdx = static_cast<int>(existingIt - next.begin());
      next.erase(existingIt);
      if (existingIdx < targetIdx)
        targetIdx = std::max(0, targetIdx - 1);
    }
    targetIdx = std::clamp(targetIdx, 0, static_cast<int>(next.size()));
    next.insert(next.begin() + targetIdx, folderId);
  } else if (existingIt == next.end()) {
    next.push_back(folderId);
  }
  pinned = std::move(next);
  cfg_.scheduleSave(nowMs);
}

bool TaskbarApps::reorderDockEntry(int fromDockIdx, int toDockIdx,
                                   uint64_t nowMs) {
  if (fromDockIdx == toDockIdx || fromDockIdx < 0 || toDockIdx < 0)
    return false;
  if (fromDockIdx >= static_cast<int>(dockEntries_.size()) ||
      toDockIdx >= static_cast<int>(dockEntries_.size())) {
    return false;
  }

  const auto &src = dockEntries_[fromDockIdx];
  const auto &dst = dockEntries_[toDockIdx];
  if (src.appId == "SEPARATOR" || dst.appId == "SEPARATOR")
    return false;

  std::string srcId = normalizeId(src.appId);
  std::string dstId = normalizeId(dst.appId);

  auto &pinned = cfg_.mutableConfig().pinnedApps;
  std::vector<std::string> next;
  for (const auto &x : pinned) {
    std::string nx = normalizeId(x);
    if (!nx.empty())
      next.push_back(nx);
  }
  if (std::find(next.begin(), next.end(), "apps") == next.end()) {
    next.push_back("apps");
  }
  if (std::find(next.begin(), next.end(), srcId) == next.end()) {
    next.push_back(srcId);
  }
  if (std::find(next.begin(), next.end(), dstId) == next.end()) {
    next.push_back(dstId);
  }

  auto srcIt = std::find(next.begin(), next.end(), srcId);
  auto dstIt = std::find(next.begin(), next.end(), dstId);
  if (srcIt == next.end() || dstIt == next.end() || srcIt == dstIt)
    return false;

  int srcIdx = static_cast<int>(srcIt - next.begin());
  int dstIdx = static_cast<int>(dstIt - next.begin());
  std::string item = next[srcIdx];
  next.erase(next.begin() + srcIdx);
  next.insert(next.begin() + dstIdx, item);

  pinned = std::move(next);
  cfg_.scheduleSave(nowMs);
  return true;
}

void TaskbarApps::rebuild(
    const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels,
    uint64_t /*nowMs*/) {
  allApps_.clear();
  dockEntries_.clear();

  std::vector<std::string> order;
  std::unordered_map<std::string, TaskbarAppEntry> map;

  std::vector<std::string> pinnedApps;
  pinnedApps.reserve(cfg_.config().pinnedApps.size() + 1);
  for (const auto &raw : cfg_.config().pinnedApps) {
    std::string n = normalizeId(raw);
    if (!n.empty())
      pinnedApps.push_back(std::move(n));
  }
  if (std::find(pinnedApps.begin(), pinnedApps.end(), "apps") ==
      pinnedApps.end()) {
    pinnedApps.push_back("apps");
  }

  for (const auto &appId : pinnedApps) {
    if (map.find(appId) == map.end()) {
      TaskbarAppEntry e;
      e.appId = appId;
      e.pinned = true;
      map[appId] = std::move(e);
      order.push_back(appId);
    }
  }

  const auto &patterns = cfg_.config().ignoredAppRegexes;
  if (patterns != cachedIgnoredPatterns_) {
    cachedIgnoredPatterns_ = patterns;
    cachedIgnoredRegexes_.clear();
    for (const auto &pat : patterns) {
      if (pat.size() > 256)
        continue;
      try {
        cachedIgnoredRegexes_.emplace_back(pat, std::regex_constants::icase);
      } catch (const std::regex_error &) {
      }
    }
  }

  auto isIgnored = [&](const std::string &appId) {
    if (cachedIgnoredRegexes_.empty() || appId.size() > 512)
      return false;
    for (const auto &re : cachedIgnoredRegexes_) {
      try {
        if (std::regex_search(appId, re))
          return true;
      } catch (const std::regex_error &) {
      }
    }
    return false;
  };

  bool hasUnpinned = false;
  for (const auto &tl : toplevels) {
    if (!tl || tl->appId.empty())
      continue;
    if (isIgnored(tl->appId))
      continue;
    std::string low = DesktopEntries::toLower(tl->appId);
    if (map.find(low) == map.end()) {
      hasUnpinned = true;
      break;
    }
  }

  if (hasUnpinned && !pinnedApps.empty()) {
    TaskbarAppEntry sep;
    sep.appId = "SEPARATOR";
    sep.pinned = false;
    map["SEPARATOR"] = std::move(sep);
    order.push_back("SEPARATOR");
  }

  for (const auto &tl : toplevels) {
    if (!tl || tl->appId.empty())
      continue;
    if (isIgnored(tl->appId))
      continue;
    std::string low = DesktopEntries::toLower(tl->appId);
    auto it = map.find(low);
    if (it == map.end()) {
      TaskbarAppEntry e;
      e.appId = low;
      e.pinned = false;
      it = map.emplace(low, std::move(e)).first;
      order.push_back(low);
    }
    it->second.toplevels.push_back(tl);
  }

  allApps_.reserve(order.size());
  dockEntries_.reserve(order.size());
  for (const auto &key : order) {
    auto &e = map[key];
    if (DesktopEntries::toLower(e.appId) != "apps") {
      dockEntries_.push_back(e);
    }
    allApps_.push_back(std::move(e));
  }
}

} // namespace ldock

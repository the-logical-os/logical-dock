#include "services/DesktopEntries.hpp"
#include "core/ConfigManager.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace ldock {

std::string DesktopEntries::toLower(const std::string &s) {
  std::string out = s;
  for (char &c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string DesktopEntries::toTitleCase(const std::string &s) {
  std::string out;
  out.reserve(s.size());
  bool cap = true;
  for (char c : s) {
    if (c == '-' || c == '_' || c == '.' || c == ' ') {
      out.push_back(' ');
      cap = true;
    } else {
      out.push_back(
          cap ? static_cast<char>(std::toupper(static_cast<unsigned char>(c)))
              : c);
      cap = false;
    }
  }
  return out;
}

static std::string trim(const std::string &s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])))
    ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
    --b;
  return s.substr(a, b - a);
}

static std::string extractExecBasenameLower(const std::string &execLine) {
  size_t i = 0;
  while (i < execLine.size() &&
         std::isspace(static_cast<unsigned char>(execLine[i])))
    ++i;
  if (i >= execLine.size())
    return "";

  std::string token;
  if (execLine[i] == '"' || execLine[i] == '\'') {
    char q = execLine[i++];
    size_t end = execLine.find(q, i);
    token = (end == std::string::npos) ? execLine.substr(i)
                                       : execLine.substr(i, end - i);
  } else {
    size_t end = i;
    while (end < execLine.size() &&
           !std::isspace(static_cast<unsigned char>(execLine[end])))
      ++end;
    token = execLine.substr(i, end - i);
  }
  size_t slash = token.rfind('/');
  if (slash != std::string::npos)
    token = token.substr(slash + 1);
  return DesktopEntries::toLower(token);
}

DesktopEntries::DesktopEntries() { reload(); }

void DesktopEntries::clearIconCache() { guessIconCache_.clear(); }

void DesktopEntries::reload() {
  entries_.clear();
  byIdLower_.clear();
  byWmClassLower_.clear();
  heuristicCache_.clear();
  guessIconCache_.clear();

  std::vector<std::string> dirs;
  std::string home = ConfigManager::homeDir();
  const char *xdgDataHome = std::getenv("XDG_DATA_HOME");
  std::string dataHome = (xdgDataHome && *xdgDataHome)
                             ? std::string(xdgDataHome)
                             : (home + "/.local/share");

  dirs.push_back(dataHome + "/applications");
  dirs.push_back(dataHome + "/flatpak/exports/share/applications");

  const char *xdgDataDirs = std::getenv("XDG_DATA_DIRS");
  std::string dataDirs =
      (xdgDataDirs && *xdgDataDirs)
          ? std::string(xdgDataDirs)
          : "/var/lib/flatpak/exports/share:/usr/local/share:/usr/share";

  std::stringstream ss(dataDirs);
  std::string item;
  while (std::getline(ss, item, ':')) {
    if (!item.empty()) {
      dirs.push_back(item + "/applications");
    }
  }

  for (const auto &d : dirs) {
    scanDirectory(d);
  }
}

void DesktopEntries::scanDirectory(const std::string &dirPath) {
  std::error_code ec;
  if (!fs::exists(dirPath, ec) || !fs::is_directory(dirPath, ec))
    return;

  for (fs::recursive_directory_iterator
           it(dirPath, fs::directory_options::follow_directory_symlink, ec),
       end;
       it != end && !ec; it.increment(ec)) {
    if (!it->is_regular_file(ec))
      continue;
    if (it->path().extension() != ".desktop")
      continue;

    fs::path rel = fs::relative(it->path(), dirPath, ec);
    if (ec)
      continue;
    std::string id = rel.string();
    // Subdirectory desktop IDs use '-' instead of '/' per XDG spec
    std::replace(id.begin(), id.end(), '/', '-');
    if (id.size() > 8 && id.compare(id.size() - 8, 8, ".desktop") == 0) {
      id.resize(id.size() - 8);
    }

    std::string idLow = toLower(id);
    if (byIdLower_.count(idLow))
      continue; // Higher-priority directory wins

    auto entry = parseDesktopFile(it->path().string(), id);
    if (!entry)
      continue;

    entries_.push_back(entry);
    byIdLower_[idLow] = entry;
    if (!entry->startupWMClass.empty()) {
      std::string wmLow = toLower(entry->startupWMClass);
      if (!byWmClassLower_.count(wmLow)) {
        byWmClassLower_[wmLow] = entry;
      }
    }
  }
}

std::shared_ptr<DesktopEntry>
DesktopEntries::parseDesktopFile(const std::string &filePath,
                                 const std::string &desktopId) {
  std::ifstream ifs(filePath);
  if (!ifs.is_open())
    return nullptr;

  auto entry = std::make_shared<DesktopEntry>();
  entry->id = desktopId;
  entry->idLower = toLower(desktopId);
  entry->desktopPath = filePath;

  enum SectionType { SecNone, SecMain, SecAction };
  SectionType sec = SecNone;
  DesktopAction currentAction;
  bool hasCurrentAction = false;
  std::vector<std::string> declaredActions;

  auto flushAction = [&]() {
    if (hasCurrentAction && !currentAction.id.empty() &&
        !currentAction.name.empty() && !currentAction.exec.empty()) {
      entry->actions.push_back(currentAction);
    }
    currentAction = DesktopAction{};
    hasCurrentAction = false;
  };

  std::string line;
  bool hidden = false;
  while (std::getline(ifs, line)) {
    line = trim(line);
    if (line.empty() || line[0] == '#')
      continue;

    if (line.front() == '[' && line.back() == ']') {
      flushAction();
      std::string header = line.substr(1, line.size() - 2);
      if (header == "Desktop Entry") {
        sec = SecMain;
      } else if (header.rfind("Desktop Action ", 0) == 0) {
        sec = SecAction;
        currentAction = DesktopAction{};
        currentAction.id = header.substr(15);
        hasCurrentAction = true;
      } else {
        sec = SecNone;
      }
      continue;
    }

    auto eq = line.find('=');
    if (eq == std::string::npos)
      continue;
    std::string key = trim(line.substr(0, eq));
    std::string val = trim(line.substr(eq + 1));

    if (sec == SecMain) {
      if (key == "Type" && val != "Application") {
        return nullptr;
      } else if (key == "Hidden" && val == "true") {
        hidden = true;
      } else if (key == "NoDisplay" && val == "true") {
        entry->noDisplay = true;
      } else if (key == "Name") {
        entry->name = val;
      } else if (key == "Icon") {
        entry->icon = val;
      } else if (key == "Exec") {
        entry->exec = val;
      } else if (key == "StartupWMClass") {
        entry->startupWMClass = val;
      } else if (key == "Path") {
        entry->path = val;
      } else if (key == "Terminal") {
        entry->terminal = (val == "true");
      } else if (key == "Actions") {
        std::stringstream ss(val);
        std::string act;
        while (std::getline(ss, act, ';')) {
          if (!act.empty())
            declaredActions.push_back(act);
        }
      }
    } else if (sec == SecAction && hasCurrentAction) {
      if (key == "Name")
        currentAction.name = val;
      else if (key == "Icon")
        currentAction.icon = val;
      else if (key == "Exec")
        currentAction.exec = val;
    }
  }
  flushAction();

  if (hidden || entry->name.empty())
    return nullptr;

  entry->nameLower = toLower(entry->name);
  entry->iconLower = toLower(entry->icon);
  entry->execBinLower = extractExecBasenameLower(entry->exec);

  // Keep actions ordered according to Actions= key if provided
  if (!declaredActions.empty() && !entry->actions.empty()) {
    std::vector<DesktopAction> ordered;
    for (const auto &aid : declaredActions) {
      for (const auto &a : entry->actions) {
        if (a.id == aid) {
          ordered.push_back(a);
          break;
        }
      }
    }
    if (!ordered.empty())
      entry->actions = std::move(ordered);
  }

  return entry;
}

std::shared_ptr<const DesktopEntry>
DesktopEntries::byId(const std::string &id) const {
  if (id.empty())
    return nullptr;
  std::string low = toLower(id);
  if (low.size() > 8 && low.compare(low.size() - 8, 8, ".desktop") == 0) {
    low.resize(low.size() - 8);
  }
  auto it = byIdLower_.find(low);
  if (it != byIdLower_.end())
    return it->second;
  return nullptr;
}

std::shared_ptr<const DesktopEntry>
DesktopEntries::heuristicLookup(const std::string &appId) const {
  if (appId.empty())
    return nullptr;
  std::string low = toLower(appId);
  if (low.size() > 8 && low.compare(low.size() - 8, 8, ".desktop") == 0) {
    low.resize(low.size() - 8);
  }

  if (auto cit = heuristicCache_.find(low); cit != heuristicCache_.end()) {
    return cit->second;
  }

  auto cacheAndReturn = [&](std::shared_ptr<const DesktopEntry> res) {
    if (heuristicCache_.size() >= 256)
      heuristicCache_.clear();
    heuristicCache_[low] = res;
    return res;
  };

  // 1. Exact id
  if (auto it = byIdLower_.find(low); it != byIdLower_.end())
    return cacheAndReturn(it->second);

  // 2. StartupWMClass
  if (auto it = byWmClassLower_.find(low); it != byWmClassLower_.end())
    return cacheAndReturn(it->second);

  // 3. Common substitutions
  static const std::unordered_map<std::string, std::string> idSubs = {
      {"code-url-handler", "code"},
      {"code", "code"},
      {"codium", "codium"},
      {"gnome-tweaks", "org.gnome.tweaks"},
      {"pavucontrol-qt", "pavucontrol"},
      {"footclient", "foot"},
      {"org.telegram.desktop._90073635792e5728742627e11954ca8f",
       "org.telegram.desktop"}};
  if (auto subIt = idSubs.find(low); subIt != idSubs.end()) {
    if (auto it = byIdLower_.find(subIt->second); it != byIdLower_.end())
      return cacheAndReturn(it->second);
  }

  // 4. Telegram flatpak/hash suffix e.g. org.telegram.desktop._<hash>
  size_t hashPos = low.rfind("._");
  if (hashPos != std::string::npos) {
    std::string stripped = low.substr(0, hashPos);
    if (auto it = byIdLower_.find(stripped); it != byIdLower_.end())
      return cacheAndReturn(it->second);
  }

  // 5. Reverse-domain tail or prefix match
  size_t dot = low.rfind('.');
  std::string tail = (dot != std::string::npos) ? low.substr(dot + 1) : low;
  if (auto it = byIdLower_.find(tail); it != byIdLower_.end())
    return cacheAndReturn(it->second);
  if (auto it = byWmClassLower_.find(tail); it != byWmClassLower_.end())
    return cacheAndReturn(it->second);

  // 6. Scan entries for partial ID / pre-parsed Exec basename match
  for (const auto &e : entries_) {
    if (e->idLower == low || e->idLower.find(low) != std::string::npos) {
      return cacheAndReturn(e);
    }
    if (!e->execBinLower.empty() &&
        (e->execBinLower == low || e->execBinLower == tail)) {
      return cacheAndReturn(e);
    }
  }
  return cacheAndReturn(nullptr);
}

static int fuzzySubsequenceScore(const std::string &queryLow,
                                 const std::string &targetLow) {
  if (queryLow.empty() || targetLow.empty())
    return -1;
  if (targetLow == queryLow)
    return 1000;
  if (targetLow.find(queryLow) != std::string::npos)
    return 500 - static_cast<int>(targetLow.size());
  size_t qi = 0;
  int consecutive = 0;
  int score = 0;
  for (size_t ti = 0; ti < targetLow.size() && qi < queryLow.size(); ++ti) {
    if (targetLow[ti] == queryLow[qi]) {
      score += 10 + consecutive * 5;
      consecutive++;
      qi++;
    } else {
      consecutive = 0;
    }
  }
  return (qi == queryLow.size()) ? score : -1;
}

std::string DesktopEntries::guessIcon(
    const std::string &str,
    const std::function<bool(const std::string &)> &iconExists) const {
  if (str.empty())
    return "image-missing";

  if (auto cit = guessIconCache_.find(str); cit != guessIconCache_.end()) {
    return cit->second;
  }

  auto cacheAndReturn = [&](std::string res) {
    if (guessIconCache_.size() >= 256)
      guessIconCache_.clear();
    guessIconCache_[str] = res;
    return res;
  };

  // 1. Desktop entry direct lookup
  if (auto entry = byId(str)) {
    if (!entry->icon.empty())
      return cacheAndReturn(entry->icon);
  }

  // 2. Heuristic lookup (handles hashed IDs like org.telegram.desktop._...)
  if (auto heur = heuristicLookup(str)) {
    if (!heur->icon.empty() && iconExists(heur->icon))
      return cacheAndReturn(heur->icon);
  }

  // 3. Normal substitutions from AppSearch.qml
  static const std::unordered_map<std::string, std::string> substitutions = {
      {"code-url-handler", "visual-studio-code"},
      {"Code", "visual-studio-code"},
      {"code", "visual-studio-code"},
      {"gnome-tweaks", "org.gnome.tweaks"},
      {"pavucontrol-qt", "pavucontrol"},
      {"wps", "wps-office2019-kprometheus"},
      {"wpsoffice", "wps-office2019-kprometheus"},
      {"footclient", "foot"},
  };
  if (auto it = substitutions.find(str); it != substitutions.end())
    return cacheAndReturn(it->second);
  std::string low = toLower(str);
  if (auto it = substitutions.find(low); it != substitutions.end())
    return cacheAndReturn(it->second);

  // 4. Fast zero-regex pattern substitutions from AppSearch.qml
  if (str.rfind("steam_app_", 0) == 0 && str.size() > 10) {
    bool allDigits = true;
    for (size_t i = 10; i < str.size(); ++i) {
      if (!std::isdigit(static_cast<unsigned char>(str[i]))) {
        allDigits = false;
        break;
      }
    }
    if (allDigits)
      return cacheAndReturn("steam_icon_" + str.substr(10));
  }
  if (str.find("Minecraft") != std::string::npos)
    return cacheAndReturn("minecraft");
  if (str.find("polkit") != std::string::npos)
    return cacheAndReturn("system-lock-screen");
  if (str.find("gcr") != std::string::npos &&
      str.find("prompter") != std::string::npos) {
    return cacheAndReturn("system-lock-screen");
  }

  // 5. Direct icon exists
  if (iconExists(str))
    return cacheAndReturn(str);
  if (iconExists(low))
    return cacheAndReturn(low);

  // Reverse domain tail
  size_t dot = str.rfind('.');
  if (dot != std::string::npos) {
    std::string tail = str.substr(dot + 1);
    if (iconExists(tail))
      return cacheAndReturn(tail);
    std::string tailLow = toLower(tail);
    if (iconExists(tailLow))
      return cacheAndReturn(tailLow);
  }

  // Kebab normalized
  std::string kebab = low;
  for (char &c : kebab) {
    if (std::isspace(static_cast<unsigned char>(c)) || c == '_')
      c = '-';
  }
  if (iconExists(kebab))
    return cacheAndReturn(kebab);

  // 6. Fuzzy match against desktop entries' pre-lowercased icons & names
  int bestScore = -1;
  std::string bestIcon;
  for (const auto &e : entries_) {
    if (e->icon.empty())
      continue;
    int sc = std::max(fuzzySubsequenceScore(low, e->iconLower),
                      fuzzySubsequenceScore(low, e->nameLower));
    if (sc > bestScore && iconExists(e->icon)) {
      bestScore = sc;
      bestIcon = e->icon;
    }
  }
  if (!bestIcon.empty())
    return cacheAndReturn(bestIcon);

  if (auto heur = heuristicLookup(str)) {
    if (!heur->icon.empty())
      return cacheAndReturn(heur->icon);
  }

  return cacheAndReturn("application-x-executable");
}

static std::vector<std::string> shellSplitArgs(const std::string &str) {
  std::vector<std::string> out;
  std::string cur;
  bool inToken = false;
  char quote = 0;

  for (size_t i = 0; i < str.size(); ++i) {
    char c = str[i];
    if (quote) {
      if (c == quote) {
        quote = 0;
      } else if (c == '\\' && quote == '"' && i + 1 < str.size()) {
        cur.push_back(str[++i]);
      } else {
        cur.push_back(c);
      }
      continue;
    }
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (inToken) {
        out.push_back(std::move(cur));
        cur.clear();
        inToken = false;
      }
      continue;
    }
    if (c == '\'' || c == '"') {
      quote = c;
      inToken = true;
      continue;
    }
    if (c == '\\' && i + 1 < str.size()) {
      cur.push_back(str[++i]);
      inToken = true;
      continue;
    }
    cur.push_back(c);
    inToken = true;
  }
  if (inToken) {
    out.push_back(std::move(cur));
  }
  return out;
}

static std::vector<std::string>
expandDesktopExecArgs(const std::string &execLine,
                      const std::string &iconName,
                      const std::string &displayName,
                      const std::string &desktopPath) {
  auto tokens = shellSplitArgs(execLine);
  std::vector<std::string> out;
  out.reserve(tokens.size() + 1);
  for (const std::string &tok : tokens) {
    if (tok == "%f" || tok == "%F" || tok == "%u" || tok == "%U" ||
        tok == "%d" || tok == "%D" || tok == "%n" || tok == "%N" ||
        tok == "%v" || tok == "%m") {
      continue;
    }
    if (tok == "%i") {
      if (!iconName.empty()) {
        out.push_back("--icon");
        out.push_back(iconName);
      }
      continue;
    }
    if (tok == "%c") {
      if (!displayName.empty())
        out.push_back(displayName);
      continue;
    }
    if (tok == "%k") {
      if (!desktopPath.empty())
        out.push_back(desktopPath);
      continue;
    }
    std::string expanded;
    expanded.reserve(tok.size());
    for (size_t j = 0; j < tok.size(); ++j) {
      if (tok[j] == '%' && j + 1 < tok.size()) {
        char code = tok[++j];
        if (code == '%')
          expanded.push_back('%');
        else if (code == 'c')
          expanded += displayName;
        else if (code == 'k')
          expanded += desktopPath;
        // Drop other inline field codes cleanly without shell interpolation.
      } else {
        expanded.push_back(tok[j]);
      }
    }
    if (!expanded.empty())
      out.push_back(std::move(expanded));
  }
  return out;
}

void DesktopEntries::executeCommand(const std::string &execLine,
                                    const std::string &workingDir,
                                    const std::string &iconName,
                                    const std::string &displayName,
                                    const std::string &desktopPath) {
  auto args =
      expandDesktopExecArgs(execLine, iconName, displayName, desktopPath);
  if (args.empty())
    return;

  // Build argv strictly before fork() to avoid post-fork heap allocations.
  std::vector<char *> cargs;
  cargs.reserve(args.size() + 1);
  for (const auto &a : args)
    cargs.push_back(const_cast<char *>(a.c_str()));
  cargs.push_back(nullptr);

  pid_t pid = fork();
  if (pid == 0) {
    setsid();
    // Double-fork so child is reparented to init and never becomes a zombie
    pid_t pid2 = fork();
    if (pid2 == 0) {
      if (!workingDir.empty()) {
        if (chdir(workingDir.c_str()) != 0) {
        }
      }
      execvp(cargs[0], cargs.data());
      _exit(127);
    }
    _exit(0);
  } else if (pid > 0) {
    int status = 0;
    waitpid(pid, &status, 0);
  }
}

void DesktopEntries::execDetached(const std::vector<std::string> &args) {
  if (args.empty())
    return;

  std::vector<char *> cargs;
  cargs.reserve(args.size() + 1);
  for (const auto &a : args)
    cargs.push_back(const_cast<char *>(a.c_str()));
  cargs.push_back(nullptr);

  pid_t pid = fork();
  if (pid == 0) {
    setsid();
    pid_t pid2 = fork();
    if (pid2 == 0) {
      execvp(cargs[0], cargs.data());
      _exit(127);
    }
    _exit(0);
  } else if (pid > 0) {
    int status = 0;
    waitpid(pid, &status, 0);
  }
}

void DesktopEntries::execShell(const std::string &cmd) {
  execDetached({"sh", "-c", cmd});
}

} // namespace ldock

#include "services/ProgressTracker.hpp"
#include "core/ConfigManager.hpp"
#include "services/DesktopEntries.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

using json = nlohmann::json;

namespace ldock {

namespace {

constexpr uint64_t kTerminalPollIntervalMs = 1000;

const char *kDockIntrospectionXml = R"XML(
<node>
  <interface name="org.quickshell.DockProgress">
    <method name="SetProgress">
      <arg type="s" name="app_id" direction="in"/>
      <arg type="d" name="progress" direction="in"/>
      <arg type="b" name="visible" direction="in"/>
    </method>
    <method name="SetIndeterminate">
      <arg type="s" name="app_id" direction="in"/>
      <arg type="b" name="visible" direction="in"/>
    </method>
    <method name="ClearProgress">
      <arg type="s" name="app_id" direction="in"/>
    </method>
    <method name="GetState">
      <arg type="s" name="state" direction="out"/>
    </method>
  </interface>
</node>
)XML";

const char *kJobServerIntrospectionXml = R"XML(
<node>
  <interface name="org.kde.JobViewServer">
    <method name="requestView">
      <arg type="s" name="appName" direction="in"/>
      <arg type="s" name="appIconName" direction="in"/>
      <arg type="i" name="capabilities" direction="in"/>
      <arg type="o" name="trackerPath" direction="out"/>
    </method>
  </interface>
</node>
)XML";

const char *kJobViewIntrospectionXml = R"XML(
<node>
  <interface name="org.kde.JobViewV2">
    <method name="terminate">
      <arg type="s" name="errorMessage" direction="in"/>
    </method>
    <method name="setSuspended">
      <arg type="b" name="suspended" direction="in"/>
    </method>
    <method name="setTotalAmount">
      <arg type="t" name="amount" direction="in"/>
      <arg type="s" name="unit" direction="in"/>
    </method>
    <method name="setProcessedAmount">
      <arg type="t" name="amount" direction="in"/>
      <arg type="s" name="unit" direction="in"/>
    </method>
    <method name="setPercent">
      <arg type="u" name="percent" direction="in"/>
    </method>
    <method name="setSpeed">
      <arg type="t" name="bytesPerSecond" direction="in"/>
    </method>
    <method name="setInfoMessage">
      <arg type="s" name="infoMessage" direction="in"/>
    </method>
    <method name="setDescriptionField">
      <arg type="u" name="number" direction="in"/>
      <arg type="s" name="name" direction="in"/>
      <arg type="s" name="value" direction="in"/>
      <arg type="b" name="result" direction="out"/>
    </method>
    <method name="clearDescriptionField">
      <arg type="u" name="number" direction="in"/>
    </method>
    <method name="setDestUrl">
      <arg type="v" name="destUrl" direction="in"/>
    </method>
    <method name="setError">
      <arg type="u" name="errorCode" direction="in"/>
    </method>
  </interface>
</node>
)XML";

std::string normalizeProgressAppId(const char *raw) {
  if (!raw || !*raw)
    return "";
  std::string s(raw);
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])))
    ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
    --b;
  s = s.substr(a, b - a);
  if (s.rfind("application://", 0) == 0) {
    s.erase(0, 14);
  }
  if (s.size() > 8 && s.compare(s.size() - 8, 8, ".desktop") == 0) {
    s.resize(s.size() - 8);
  }
  return DesktopEntries::toLower(s);
}

std::string resolveDownloadsPath() {
  std::string home = ConfigManager::homeDir();
  std::string userDirs = ConfigManager::configDir() + "/user-dirs.dirs";
  std::ifstream ifs(userDirs);
  if (ifs.is_open()) {
    std::string line;
    while (std::getline(ifs, line)) {
      size_t a = 0;
      while (a < line.size() &&
             std::isspace(static_cast<unsigned char>(line[a])))
        ++a;
      if (a >= line.size() || line[a] == '#')
        continue;
      if (line.compare(a, 16, "XDG_DOWNLOAD_DIR") != 0)
        continue;
      size_t eq = line.find('=', a + 16);
      if (eq == std::string::npos)
        continue;
      std::string val = line.substr(eq + 1);
      size_t va = 0;
      while (
          va < val.size() &&
          (std::isspace(static_cast<unsigned char>(val[va])) || val[va] == '"'))
        ++va;
      size_t vb = val.size();
      while (vb > va &&
             (std::isspace(static_cast<unsigned char>(val[vb - 1])) ||
              val[vb - 1] == '"'))
        --vb;
      val = val.substr(va, vb - va);
      if (val.rfind("$HOME", 0) == 0)
        val = home + val.substr(5);
      else if (val.rfind("${HOME}", 0) == 0)
        val = home + val.substr(7);
      if (!val.empty())
        return val;
    }
  }
  return home + "/Downloads";
}

bool endsWithStr(std::string_view s, std::string_view suffix) {
  return s.size() >= suffix.size() &&
         s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string readProcCommLower(int pid) {
  char path[64];
  std::snprintf(path, sizeof(path), "/proc/%d/comm", pid);
  FILE *f = std::fopen(path, "r");
  if (!f)
    return "";
  char buf[64];
  size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
  std::fclose(f);
  while (n > 0 &&
         (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
    --n;
  for (size_t i = 0; i < n; ++i) {
    buf[i] =
        static_cast<char>(std::tolower(static_cast<unsigned char>(buf[i])));
  }
  return std::string(buf, n);
}

void readProcDirectChildren(int pid, std::vector<int> &outChildren) {
  char path[96];
  std::snprintf(path, sizeof(path), "/proc/%d/task/%d/children", pid, pid);
  FILE *f = std::fopen(path, "r");
  if (!f)
    return;
  char buf[512];
  size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
  std::fclose(f);
  buf[n] = '\0';
  char *cur = buf;
  while (*cur) {
    while (*cur == ' ' || *cur == '\n')
      ++cur;
    if (!*cur)
      break;
    char *end = nullptr;
    long v = std::strtol(cur, &end, 10);
    if (end == cur)
      break;
    if (v > 0)
      outChildren.push_back(static_cast<int>(v));
    cur = end;
  }
}

bool isKnownShell(std::string_view comm) {
  return comm == "bash" || comm == "zsh" || comm == "fish" || comm == "sh" ||
         comm == "dash" || comm == "nu";
}

bool isIgnoredInteractiveCmd(std::string_view comm) {
  return comm == "vim" || comm == "nvim" || comm == "nano" || comm == "emacs" ||
         comm == "less" || comm == "more" || comm == "man" || comm == "btop" ||
         comm == "htop" || comm == "top" || comm == "nvtop" ||
         comm == "lazygit" || comm == "tmux" || comm == "zellij";
}

bool terminalPidHasBusyCommand(int rootPid) {
  std::vector<int> shellRoots;
  readProcDirectChildren(rootPid, shellRoots);
  if (shellRoots.empty())
    return false;

  std::vector<int> stack;
  for (int cpid : shellRoots) {
    std::string ccomm = readProcCommLower(cpid);
    if (ccomm.empty())
      continue;
    if (isKnownShell(ccomm)) {
      stack.push_back(cpid);
    } else if (!isIgnoredInteractiveCmd(ccomm)) {
      return true;
    }
  }

  int visited = 0;
  std::vector<int> children;
  while (!stack.empty() && visited < 64) {
    int cur = stack.back();
    stack.pop_back();
    ++visited;
    children.clear();
    readProcDirectChildren(cur, children);
    for (int scpid : children) {
      std::string scomm = readProcCommLower(scpid);
      if (scomm.empty())
        continue;
      if (!isKnownShell(scomm) && !isIgnoredInteractiveCmd(scomm)) {
        return true;
      }
      stack.push_back(scpid);
    }
  }
  return false;
}

std::string canonicalTerminalComm(std::string_view appIdLow) {
  if (appIdLow == "kitty" || endsWithStr(appIdLow, ".kitty"))
    return "kitty";
  if (appIdLow == "alacritty" || endsWithStr(appIdLow, ".alacritty"))
    return "alacritty";
  if (appIdLow == "foot" || appIdLow == "footclient" ||
      endsWithStr(appIdLow, ".foot"))
    return "foot";
  if (appIdLow == "wezterm" ||
      appIdLow.find("wezterm") != std::string_view::npos)
    return "wezterm";
  if (appIdLow == "konsole" || endsWithStr(appIdLow, ".konsole"))
    return "konsole";
  if (appIdLow.find("gnome.terminal") != std::string_view::npos ||
      appIdLow == "gnome-terminal-server")
    return "gnome-terminal-server";
  if (appIdLow.find("ptyxis") != std::string_view::npos)
    return "ptyxis";
  if (appIdLow == "xfce4-terminal" || endsWithStr(appIdLow, ".xfce4-terminal"))
    return "xfce4-terminal";
  return "";
}

bool isWordBoundaryChar(char c) {
  unsigned char uc = static_cast<unsigned char>(c);
  return !std::isalnum(uc) && c != '_';
}

bool containsAsciiWordIcase(std::string_view hay, std::string_view needle,
                            bool allowSlashPrefix = false) {
  if (needle.empty() || hay.size() < needle.size())
    return false;
  for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(hay[i])) != needle[0])
      continue;
    if (i > 0) {
      char prev = hay[i - 1];
      if (allowSlashPrefix) {
        if (!std::isspace(static_cast<unsigned char>(prev)) && prev != '/')
          continue;
      } else {
        if (!isWordBoundaryChar(prev))
          continue;
      }
    }
    bool match = true;
    for (size_t j = 1; j < needle.size(); ++j) {
      if (std::tolower(static_cast<unsigned char>(hay[i + j])) != needle[j]) {
        match = false;
        break;
      }
    }
    if (!match)
      continue;
    size_t after = i + needle.size();
    if (after < hay.size() && !isWordBoundaryChar(hay[after]))
      continue;
    return true;
  }
  return false;
}

bool parseTitlePercentage(std::string_view title, double &outPct) {
  for (size_t i = 0; i < title.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(title[i])))
      continue;
    if (i > 0) {
      char prev = title[i - 1];
      if (!std::isspace(static_cast<unsigned char>(prev)) && prev != '[' &&
          prev != '(') {
        continue;
      }
    }
    size_t j = i;
    while (j < title.size() &&
           std::isdigit(static_cast<unsigned char>(title[j])))
      ++j;
    size_t intDigits = j - i;
    if (intDigits == 0 || intDigits > 3)
      continue;

    if (j < title.size() && title[j] == '.') {
      if (intDigits > 2)
        continue;
      ++j;
      size_t fracStart = j;
      while (j < title.size() &&
             std::isdigit(static_cast<unsigned char>(title[j])))
        ++j;
      if (j == fracStart)
        continue;
    }

    char numBuf[32];
    size_t numLen = std::min(sizeof(numBuf) - 1, j - i);
    std::memcpy(numBuf, title.data() + i, numLen);
    numBuf[numLen] = '\0';

    while (j < title.size() &&
           std::isspace(static_cast<unsigned char>(title[j])))
      ++j;
    if (j >= title.size() || title[j] != '%')
      continue;
    size_t afterPct = j + 1;
    if (afterPct < title.size()) {
      char next = title[afterPct];
      if (!std::isspace(static_cast<unsigned char>(next)) && next != ']' &&
          next != ')') {
        continue;
      }
    }

    char *endPtr = nullptr;
    double val = std::strtod(numBuf, &endPtr);
    if (endPtr != numBuf && val >= 0.0 && val <= 100.0) {
      outPct = val;
      return true;
    }
  }
  return false;
}

std::string stripHexHashSuffix(const std::string &id) {
  size_t us = id.rfind('_');
  if (us == std::string::npos || us + 1 >= id.size())
    return id;
  for (size_t i = us + 1; i < id.size(); ++i) {
    char c = id[i];
    bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!hex)
      return id;
  }
  return id.substr(0, us);
}

} // namespace

ProgressTracker::ProgressTracker() = default;

ProgressTracker::~ProgressTracker() { stop(); }

bool ProgressTracker::start() {
  stop();

  setupDownloadsWatch();
  scanDownloadsDirectory(false);

  GError *err = nullptr;
  bus_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
  if (err) {
    g_error_free(err);
    err = nullptr;
  }
  if (!bus_) {
    recomputeEffectiveProgress(false);
    return false;
  }

  dockNodeInfo_ = g_dbus_node_info_new_for_xml(kDockIntrospectionXml, nullptr);
  jobServerNodeInfo_ =
      g_dbus_node_info_new_for_xml(kJobServerIntrospectionXml, nullptr);
  jobViewNodeInfo_ =
      g_dbus_node_info_new_for_xml(kJobViewIntrospectionXml, nullptr);

  static const GDBusInterfaceVTable kDockVTable = {
      onDockMethodCall, nullptr, nullptr, {nullptr}};
  if (dockNodeInfo_ && dockNodeInfo_->interfaces &&
      dockNodeInfo_->interfaces[0]) {
    dockRegId_ = g_dbus_connection_register_object(
        bus_, "/DockProgress", dockNodeInfo_->interfaces[0], &kDockVTable, this,
        nullptr, nullptr);
  }

  static const GDBusInterfaceVTable kJobServerVTable = {
      onJobServerMethodCall, nullptr, nullptr, {nullptr}};
  if (jobServerNodeInfo_ && jobServerNodeInfo_->interfaces &&
      jobServerNodeInfo_->interfaces[0]) {
    jobServerRegId_ = g_dbus_connection_register_object(
        bus_, "/JobViewServer", jobServerNodeInfo_->interfaces[0],
        &kJobServerVTable, this, nullptr, nullptr);
  }

  ownedNameIds_.push_back(g_bus_own_name_on_connection(
      bus_, "org.quickshell.DockProgress",
      static_cast<GBusNameOwnerFlags>(G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT |
                                      G_BUS_NAME_OWNER_FLAGS_REPLACE),
      nullptr, nullptr, nullptr, nullptr));
  ownedNameIds_.push_back(g_bus_own_name_on_connection(
      bus_, "com.canonical.Unity", G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, nullptr,
      nullptr, nullptr, nullptr));
  ownedNameIds_.push_back(g_bus_own_name_on_connection(
      bus_, "org.kde.JobViewServer", G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
      nullptr, nullptr, nullptr, nullptr));
  ownedNameIds_.push_back(g_bus_own_name_on_connection(
      bus_, "org.kde.kuiserver", G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, nullptr,
      nullptr, nullptr, nullptr));

  unitySubId_ = g_dbus_connection_signal_subscribe(
      bus_, nullptr, "com.canonical.Unity.LauncherEntry", "Update", nullptr,
      nullptr, G_DBUS_SIGNAL_FLAGS_NONE, onUnitySignal, this, nullptr);

  // Server-side arg0="org.gtk.Application" match rule prevents waking on
  // unrelated PropertiesChanged signals
  gtkPropsSubId_ = g_dbus_connection_signal_subscribe(
      bus_, nullptr, "org.freedesktop.DBus.Properties", "PropertiesChanged",
      nullptr, "org.gtk.Application", G_DBUS_SIGNAL_FLAGS_NONE,
      onGtkPropertiesChanged, this, nullptr);

  recomputeEffectiveProgress(false);
  return true;
}

void ProgressTracker::stop() {
  if (dlInotifyFd_ >= 0) {
    if (dlInotifyWd_ >= 0) {
      inotify_rm_watch(dlInotifyFd_, dlInotifyWd_);
      dlInotifyWd_ = -1;
    }
    close(dlInotifyFd_);
    dlInotifyFd_ = -1;
  }

  if (bus_) {
    for (auto &kv : kdeJobs_) {
      if (kv.second.regId != 0) {
        g_dbus_connection_unregister_object(bus_, kv.second.regId);
      }
    }
    kdeJobs_.clear();

    if (unitySubId_ != 0) {
      g_dbus_connection_signal_unsubscribe(bus_, unitySubId_);
      unitySubId_ = 0;
    }
    if (gtkPropsSubId_ != 0) {
      g_dbus_connection_signal_unsubscribe(bus_, gtkPropsSubId_);
      gtkPropsSubId_ = 0;
    }
    if (nameOwnerSubId_ != 0) {
      g_dbus_connection_signal_unsubscribe(bus_, nameOwnerSubId_);
      nameOwnerSubId_ = 0;
    }
    for (guint id : ownedNameIds_) {
      if (id != 0)
        g_bus_unown_name(id);
    }
    ownedNameIds_.clear();

    if (dockRegId_ != 0) {
      g_dbus_connection_unregister_object(bus_, dockRegId_);
      dockRegId_ = 0;
    }
    if (jobServerRegId_ != 0) {
      g_dbus_connection_unregister_object(bus_, jobServerRegId_);
      jobServerRegId_ = 0;
    }

    g_object_unref(bus_);
    bus_ = nullptr;
  }

  if (dockNodeInfo_) {
    g_dbus_node_info_unref(dockNodeInfo_);
    dockNodeInfo_ = nullptr;
  }
  if (jobServerNodeInfo_) {
    g_dbus_node_info_unref(jobServerNodeInfo_);
    jobServerNodeInfo_ = nullptr;
  }
  if (jobViewNodeInfo_) {
    g_dbus_node_info_unref(jobViewNodeInfo_);
    jobViewNodeInfo_ = nullptr;
  }

  senderCommCache_.clear();
  gtkBusyBySender_.clear();
  explicitProgress_.clear();
  busyTerminals_.clear();
  progressMap_.clear();
}

void ProgressTracker::updateNameOwnerWatch() {
  if (!bus_)
    return;
  bool needWatch = !kdeJobs_.empty() || !gtkBusyBySender_.empty();
  if (needWatch && nameOwnerSubId_ == 0) {
    nameOwnerSubId_ = g_dbus_connection_signal_subscribe(
        bus_, "org.freedesktop.DBus", "org.freedesktop.DBus",
        "NameOwnerChanged", "/org/freedesktop/DBus", nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE, onNameOwnerChanged, this, nullptr);
  } else if (!needWatch && nameOwnerSubId_ != 0) {
    g_dbus_connection_signal_unsubscribe(bus_, nameOwnerSubId_);
    nameOwnerSubId_ = 0;
  }
}

void ProgressTracker::setupDownloadsWatch() {
  downloadsDir_ = resolveDownloadsPath();
  struct stat st{};
  if (::stat(downloadsDir_.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
    return;
  }
  dlInotifyFd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (dlInotifyFd_ >= 0) {
    dlInotifyWd_ =
        inotify_add_watch(dlInotifyFd_, downloadsDir_.c_str(),
                          IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO);
  }
}

void ProgressTracker::scanDownloadsDirectory(bool notify) {
  bool nextChrome = false;
  bool nextFirefox = false;

  if (!downloadsDir_.empty()) {
    if (DIR *d = opendir(downloadsDir_.c_str())) {
      while (struct dirent *ent = readdir(d)) {
        std::string_view name(ent->d_name);
        if (endsWithStr(name, ".crdownload")) {
          nextChrome = true;
        } else if (endsWithStr(name, ".part")) {
          nextFirefox = true;
        }
        if (nextChrome && nextFirefox)
          break;
      }
      closedir(d);
    }
  }

  if (nextChrome != hasChromeDownload_ || nextFirefox != hasFirefoxDownload_) {
    hasChromeDownload_ = nextChrome;
    hasFirefoxDownload_ = nextFirefox;
    recomputeEffectiveProgress(notify);
  }
}

void ProgressTracker::processInotify() {
  if (dlInotifyFd_ < 0)
    return;
  char buf[2048] __attribute__((aligned(__alignof__(struct inotify_event))));
  bool any = false;
  while (true) {
    ssize_t n = read(dlInotifyFd_, buf, sizeof(buf));
    if (n <= 0)
      break;
    any = true;
  }
  if (any) {
    scanDownloadsDirectory(true);
  }
}

bool ProgressTracker::isTerminalAppId(const std::string &appId) {
  if (appId.empty())
    return false;
  return !canonicalTerminalComm(DesktopEntries::toLower(appId)).empty();
}

bool ProgressTracker::hasOpenTerminal(
    const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels) {
  for (const auto &tl : toplevels) {
    if (tl && isTerminalAppId(tl->appId))
      return true;
  }
  return false;
}

void ProgressTracker::checkActiveTerminals(
    const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels,
    const HyprlandClient &hypr) {
  std::unordered_set<std::string> openTerms;
  std::unordered_map<std::string, std::vector<int>> termPids;

  for (const auto &tl : toplevels) {
    if (!tl || tl->appId.empty())
      continue;
    std::string termComm =
        canonicalTerminalComm(DesktopEntries::toLower(tl->appId));
    if (termComm.empty())
      continue;
    openTerms.insert(termComm);
    if (termPids.find(termComm) == termPids.end()) {
      termPids[termComm] = hypr.pidsForApp(tl->appId);
    }
  }

  std::unordered_set<std::string> nextBusy;
  if (!openTerms.empty()) {
    // Fallback /proc scan ONLY if Hyprland didn't report a PID for an open
    // terminal
    bool needFallbackScan = false;
    for (const auto &t : openTerms) {
      if (termPids[t].empty()) {
        needFallbackScan = true;
        break;
      }
    }
    if (needFallbackScan) {
      if (DIR *d = opendir("/proc")) {
        while (struct dirent *ent = readdir(d)) {
          if (!std::isdigit(static_cast<unsigned char>(ent->d_name[0])))
            continue;
          int pid = std::atoi(ent->d_name);
          if (pid <= 0)
            continue;
          std::string comm = readProcCommLower(pid);
          if (openTerms.count(comm)) {
            termPids[comm].push_back(pid);
          }
        }
        closedir(d);
      }
    }

    for (const auto &kv : termPids) {
      for (int pid : kv.second) {
        if (terminalPidHasBusyCommand(pid)) {
          nextBusy.insert(kv.first);
          break;
        }
      }
    }
  }

  if (nextBusy != busyTerminals_) {
    busyTerminals_ = std::move(nextBusy);
    recomputeEffectiveProgress(true);
  }
}

void ProgressTracker::tick(
    uint64_t nowMs, const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels,
    const HyprlandClient &hypr, bool anyDockVisible) {
  bool openTerm = hasOpenTerminal(toplevels);
  if (!openTerm) {
    if (!busyTerminals_.empty()) {
      busyTerminals_.clear();
      recomputeEffectiveProgress(true);
    }
    return;
  }
  if (!anyDockVisible)
    return;

  if (lastTermCheckMs_ == 0 ||
      (nowMs - lastTermCheckMs_) >= kTerminalPollIntervalMs) {
    lastTermCheckMs_ = nowMs;
    checkActiveTerminals(toplevels, hypr);
  }
}

uint64_t ProgressTracker::nextWakeupMs(
    uint64_t nowMs, const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels,
    bool anyDockVisible) const {
  if (!anyDockVisible || !hasOpenTerminal(toplevels)) {
    return UINT64_MAX;
  }
  uint64_t due = (lastTermCheckMs_ == 0)
                     ? nowMs
                     : (lastTermCheckMs_ + kTerminalPollIntervalMs);
  return (due <= nowMs) ? 0 : (due - nowMs);
}

void ProgressTracker::recomputeEffectiveProgress(bool notify) {
  std::unordered_map<std::string, ProgressInfo> next;

  // 1. Lowest priority: terminal busy, browser downloads, GTK Busy
  for (const auto &term : busyTerminals_) {
    next[term] = ProgressInfo{-1.0, true, true};
  }
  if (hasChromeDownload_) {
    next["google-chrome"] = ProgressInfo{-1.0, true, true};
  }
  if (hasFirefoxDownload_) {
    next["firefox"] = ProgressInfo{-1.0, true, true};
  }
  for (const auto &kv : gtkBusyBySender_) {
    if (!kv.second.empty()) {
      next[kv.second] = ProgressInfo{-1.0, true, true};
      next["org.gnome." + kv.second] = ProgressInfo{-1.0, true, true};
    }
  }

  // 2. Medium priority: KDE JobViewV2 transfers
  for (const auto &kv : kdeJobs_) {
    if (kv.second.info.active) {
      next[kv.second.appId] = kv.second.info;
    }
  }

  // 3. Highest priority: Unity LauncherEntry & explicit
  // org.quickshell.DockProgress CLI calls
  for (const auto &kv : explicitProgress_) {
    if (kv.second.active) {
      next[kv.first] = kv.second;
    }
  }

  if (next != progressMap_) {
    progressMap_ = std::move(next);
    if (notify && onProgressChanged) {
      onProgressChanged();
    }
  }
}

std::string ProgressTracker::serializeStateJson() const {
  json j = json::object();
  for (const auto &kv : progressMap_) {
    j[kv.first] = {
        {"progress", kv.second.indeterminate ? -1.0 : kv.second.progress},
        {"indeterminate", kv.second.indeterminate}};
  }
  return j.dump();
}

std::string ProgressTracker::resolveSenderComm(const std::string &sender) {
  if (sender.empty() || !bus_)
    return "";
  if (auto it = senderCommCache_.find(sender); it != senderCommCache_.end()) {
    return it->second;
  }
  GVariant *ret = g_dbus_connection_call_sync(
      bus_, "org.freedesktop.DBus", "/org/freedesktop/DBus",
      "org.freedesktop.DBus", "GetConnectionUnixProcessID",
      g_variant_new("(s)", sender.c_str()), G_VARIANT_TYPE("(u)"),
      G_DBUS_CALL_FLAGS_NONE, 150, nullptr, nullptr);
  if (!ret)
    return "";
  guint32 pid = 0;
  g_variant_get(ret, "(u)", &pid);
  g_variant_unref(ret);
  if (pid == 0)
    return "";

  std::string comm = readProcCommLower(static_cast<int>(pid));
  if (!comm.empty()) {
    if (senderCommCache_.size() >= 64)
      senderCommCache_.clear();
    senderCommCache_[sender] = comm;
  }
  return comm;
}

void ProgressTracker::removeKdeJob(const std::string &path, bool notify) {
  auto it = kdeJobs_.find(path);
  if (it == kdeJobs_.end())
    return;
  if (bus_ && it->second.regId != 0) {
    g_dbus_connection_unregister_object(bus_, it->second.regId);
  }
  kdeJobs_.erase(it);
  updateNameOwnerWatch();
  recomputeEffectiveProgress(notify);
}

void ProgressTracker::onDockMethodCall(GDBusConnection *, const gchar *,
                                       const gchar *, const gchar *,
                                       const gchar *methodName,
                                       GVariant *parameters,
                                       GDBusMethodInvocation *invocation,
                                       gpointer userData) {
  auto *self = static_cast<ProgressTracker *>(userData);
  std::string_view m(methodName ? methodName : "");

  if (m == "SetProgress") {
    const gchar *appId = nullptr;
    gdouble prog = -1.0;
    gboolean vis = FALSE;
    g_variant_get(parameters, "(&sdb)", &appId, &prog, &vis);
    std::string key = normalizeProgressAppId(appId);
    if (!key.empty()) {
      if (!vis || prog < -1.0) {
        self->explicitProgress_.erase(key);
      } else {
        bool ind = (prog < 0.0);
        self->explicitProgress_[key] =
            ProgressInfo{ind ? -1.0 : std::clamp(prog, 0.0, 1.0), ind, true};
      }
      self->recomputeEffectiveProgress(true);
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
  } else if (m == "SetIndeterminate") {
    const gchar *appId = nullptr;
    gboolean vis = FALSE;
    g_variant_get(parameters, "(&sb)", &appId, &vis);
    std::string key = normalizeProgressAppId(appId);
    if (!key.empty()) {
      if (!vis) {
        self->explicitProgress_.erase(key);
      } else {
        self->explicitProgress_[key] = ProgressInfo{-1.0, true, true};
      }
      self->recomputeEffectiveProgress(true);
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
  } else if (m == "ClearProgress") {
    const gchar *appId = nullptr;
    g_variant_get(parameters, "(&s)", &appId);
    std::string key = normalizeProgressAppId(appId);
    if (!key.empty()) {
      self->explicitProgress_.erase(key);
      self->recomputeEffectiveProgress(true);
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
  } else if (m == "GetState") {
    std::string state = self->serializeStateJson();
    g_dbus_method_invocation_return_value(invocation,
                                          g_variant_new("(s)", state.c_str()));
  } else {
    g_dbus_method_invocation_return_dbus_error(
        invocation, "org.freedesktop.DBus.Error.UnknownMethod",
        "Unknown method");
  }
}

void ProgressTracker::onJobServerMethodCall(
    GDBusConnection *conn, const gchar *sender, const gchar *, const gchar *,
    const gchar *methodName, GVariant *parameters,
    GDBusMethodInvocation *invocation, gpointer userData) {
  auto *self = static_cast<ProgressTracker *>(userData);
  if (!methodName || std::strcmp(methodName, "requestView") != 0) {
    g_dbus_method_invocation_return_dbus_error(
        invocation, "org.freedesktop.DBus.Error.UnknownMethod",
        "Unknown method");
    return;
  }

  const gchar *appName = nullptr;
  const gchar *appIconName = nullptr;
  gint32 caps = 0;
  g_variant_get(parameters, "(&s&si)", &appName, &appIconName, &caps);
  (void)caps;

  std::string appId = normalizeProgressAppId(appName);
  if (appId.empty())
    appId = normalizeProgressAppId(appIconName);
  if (appId.empty())
    appId = "job";

  uint64_t jid = self->nextJobId_++;
  std::string path = "/JobViewServer/Job_" + std::to_string(jid);

  static const GDBusInterfaceVTable kJobViewVTable = {
      onJobViewMethodCall, nullptr, nullptr, {nullptr}};
  guint regId = 0;
  if (self->jobViewNodeInfo_ && self->jobViewNodeInfo_->interfaces &&
      self->jobViewNodeInfo_->interfaces[0]) {
    regId = g_dbus_connection_register_object(
        conn, path.c_str(), self->jobViewNodeInfo_->interfaces[0],
        &kJobViewVTable, self, nullptr, nullptr);
  }

  KdeJob job;
  job.path = path;
  job.appId = appId;
  job.sender = sender ? sender : "";
  job.regId = regId;
  job.info = ProgressInfo{-1.0, true, true};
  self->kdeJobs_[path] = std::move(job);
  self->updateNameOwnerWatch();
  self->recomputeEffectiveProgress(true);

  g_dbus_method_invocation_return_value(invocation,
                                        g_variant_new("(o)", path.c_str()));
}

void ProgressTracker::onJobViewMethodCall(
    GDBusConnection *, const gchar *, const gchar *objectPath, const gchar *,
    const gchar *methodName, GVariant *parameters,
    GDBusMethodInvocation *invocation, gpointer userData) {
  auto *self = static_cast<ProgressTracker *>(userData);
  std::string path(objectPath ? objectPath : "");
  std::string_view m(methodName ? methodName : "");

  auto it = self->kdeJobs_.find(path);
  if (it != self->kdeJobs_.end()) {
    KdeJob &job = it->second;
    if (m == "setPercent") {
      guint32 pct = 0;
      g_variant_get(parameters, "(u)", &pct);
      job.info = ProgressInfo{std::clamp(pct / 100.0, 0.0, 1.0), false, true};
      self->recomputeEffectiveProgress(true);
    } else if (m == "setTotalAmount") {
      guint64 amount = 0;
      const gchar *unit = nullptr;
      g_variant_get(parameters, "(t&s)", &amount, &unit);
      job.totalAmount = amount;
      if (job.totalAmount > 0 && job.processedAmount > 0) {
        double p = std::clamp(static_cast<double>(job.processedAmount) /
                                  job.totalAmount,
                              0.0, 1.0);
        job.info = ProgressInfo{p, false, true};
        self->recomputeEffectiveProgress(true);
      }
    } else if (m == "setProcessedAmount") {
      guint64 amount = 0;
      const gchar *unit = nullptr;
      g_variant_get(parameters, "(t&s)", &amount, &unit);
      job.processedAmount = amount;
      if (job.totalAmount > 0) {
        double p = std::clamp(static_cast<double>(job.processedAmount) /
                                  job.totalAmount,
                              0.0, 1.0);
        job.info = ProgressInfo{p, false, true};
      } else {
        job.info = ProgressInfo{-1.0, true, true};
      }
      self->recomputeEffectiveProgress(true);
    } else if (m == "terminate") {
      self->removeKdeJob(path, true);
      g_dbus_method_invocation_return_value(invocation, nullptr);
      return;
    } else if (m == "setDescriptionField") {
      g_dbus_method_invocation_return_value(invocation,
                                            g_variant_new("(b)", TRUE));
      return;
    }
  }

  if (m == "setDescriptionField") {
    g_dbus_method_invocation_return_value(invocation,
                                          g_variant_new("(b)", FALSE));
  } else {
    g_dbus_method_invocation_return_value(invocation, nullptr);
  }
}

void ProgressTracker::onUnitySignal(GDBusConnection *, const gchar *,
                                    const gchar *, const gchar *, const gchar *,
                                    GVariant *parameters, gpointer userData) {
  auto *self = static_cast<ProgressTracker *>(userData);
  if (!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(sa{sv})")))
    return;

  const gchar *appUri = nullptr;
  GVariantIter *iter = nullptr;
  g_variant_get(parameters, "(&sa{sv})", &appUri, &iter);
  std::string appId = normalizeProgressAppId(appUri);
  if (appId.empty()) {
    if (iter)
      g_variant_iter_free(iter);
    return;
  }

  bool hasVisible = false;
  bool progressVisible = false;
  double prog = -1.0;
  bool indeterminateProp = false;

  const gchar *key = nullptr;
  GVariant *val = nullptr;
  while (iter && g_variant_iter_loop(iter, "{&sv}", &key, &val)) {
    if (!key || !val)
      continue;
    if (std::strcmp(key, "progress-visible") == 0 &&
        g_variant_is_of_type(val, G_VARIANT_TYPE_BOOLEAN)) {
      hasVisible = true;
      progressVisible = g_variant_get_boolean(val);
    } else if (std::strcmp(key, "progress") == 0) {
      if (g_variant_is_of_type(val, G_VARIANT_TYPE_DOUBLE)) {
        prog = g_variant_get_double(val);
      } else if (g_variant_is_of_type(val, G_VARIANT_TYPE_INT64)) {
        prog = static_cast<double>(g_variant_get_int64(val));
      }
    } else if (std::strcmp(key, "indeterminate") == 0 &&
               g_variant_is_of_type(val, G_VARIANT_TYPE_BOOLEAN)) {
      indeterminateProp = g_variant_get_boolean(val);
    }
  }
  if (iter)
    g_variant_iter_free(iter);

  if ((hasVisible && !progressVisible) ||
      (!hasVisible && prog < 0.0 && !indeterminateProp)) {
    self->explicitProgress_.erase(appId);
  } else if (progressVisible) {
    bool ind = (prog < 0.0) || (prog == 0.0 && indeterminateProp);
    self->explicitProgress_[appId] =
        ProgressInfo{ind ? -1.0 : std::clamp(prog, 0.0, 1.0), ind, true};
  }
  self->recomputeEffectiveProgress(true);
}

void ProgressTracker::onGtkPropertiesChanged(
    GDBusConnection *, const gchar *senderName, const gchar *, const gchar *,
    const gchar *, GVariant *parameters, gpointer userData) {
  auto *self = static_cast<ProgressTracker *>(userData);
  if (!senderName || !*senderName)
    return;
  if (!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(sa{sv}as)")))
    return;

  const gchar *iface = nullptr;
  GVariantIter *iter = nullptr;
  g_variant_get(parameters, "(&sa{sv}as)", &iface, &iter, nullptr);
  if (!iface || std::strcmp(iface, "org.gtk.Application") != 0) {
    if (iter)
      g_variant_iter_free(iter);
    return;
  }

  bool foundBusy = false;
  bool isBusy = false;
  const gchar *key = nullptr;
  GVariant *val = nullptr;
  while (iter && g_variant_iter_loop(iter, "{&sv}", &key, &val)) {
    if (key && std::strcmp(key, "Busy") == 0 && val &&
        g_variant_is_of_type(val, G_VARIANT_TYPE_BOOLEAN)) {
      foundBusy = true;
      isBusy = g_variant_get_boolean(val);
    }
  }
  if (iter)
    g_variant_iter_free(iter);
  if (!foundBusy)
    return;

  std::string sender(senderName);
  if (isBusy) {
    std::string comm = self->resolveSenderComm(sender);
    if (!comm.empty()) {
      self->gtkBusyBySender_[sender] = comm;
    }
  } else {
    self->gtkBusyBySender_.erase(sender);
  }
  self->updateNameOwnerWatch();
  self->recomputeEffectiveProgress(true);
}

void ProgressTracker::onNameOwnerChanged(GDBusConnection *, const gchar *,
                                         const gchar *, const gchar *,
                                         const gchar *, GVariant *parameters,
                                         gpointer userData) {
  auto *self = static_cast<ProgressTracker *>(userData);
  const gchar *name = nullptr;
  const gchar *oldOwner = nullptr;
  const gchar *newOwner = nullptr;
  g_variant_get(parameters, "(&s&s&s)", &name, &oldOwner, &newOwner);
  if (!oldOwner || !*oldOwner || (newOwner && *newOwner))
    return;

  std::string vanished(oldOwner);
  self->senderCommCache_.erase(vanished);

  bool changed = (self->gtkBusyBySender_.erase(vanished) > 0);
  std::vector<std::string> deadJobs;
  for (const auto &kv : self->kdeJobs_) {
    if (kv.second.sender == vanished) {
      deadJobs.push_back(kv.first);
    }
  }
  for (const auto &jp : deadJobs) {
    auto it = self->kdeJobs_.find(jp);
    if (it != self->kdeJobs_.end()) {
      if (self->bus_ && it->second.regId != 0) {
        g_dbus_connection_unregister_object(self->bus_, it->second.regId);
      }
      self->kdeJobs_.erase(it);
      changed = true;
    }
  }
  self->updateNameOwnerWatch();
  if (changed) {
    self->recomputeEffectiveProgress(true);
  }
}

ProgressInfo ProgressTracker::getProgressFromTitle(const std::string &title) {
  ProgressInfo none;
  if (title.empty())
    return none;

  double pct = 0.0;
  if (parseTitlePercentage(title, pct)) {
    return {pct / 100.0, false, true};
  }

  static constexpr std::string_view kBusyWords[] = {
      "downloading", "uploading",    "compiling",  "building",
      "copying",     "transferring", "extracting", "installing"};
  for (auto w : kBusyWords) {
    if (containsAsciiWordIcase(title, w, false)) {
      return {-1.0, true, true};
    }
  }

  static constexpr std::string_view kCliWords[] = {
      "dnf",   "dnf5", "rpm",    "apt",   "apt-get", "pacman",
      "yay",   "paru", "zypper", "curl",  "wget",    "rsync",
      "git",   "make", "ninja",  "cargo", "pip",     "pip2",
      "pip3",  "npm",  "yarn",   "pnpm",  "ffmpeg",  "tar",
      "unzip", "gzip", "bzip2",  "xz",    "dd"};
  for (auto cmd : kCliWords) {
    if (containsAsciiWordIcase(title, cmd, true)) {
      return {-1.0, true, true};
    }
  }
  return none;
}

ProgressInfo ProgressTracker::getCachedToplevelTitleProgress(
    const std::shared_ptr<ToplevelInfo> &tl) {
  if (!tl || tl->title.empty())
    return ProgressInfo{};
  if (tl->hasCachedTitleProgress && tl->cachedProgressTitle == tl->title) {
    return tl->cachedTitleProgress;
  }
  tl->cachedProgressTitle = tl->title;
  tl->cachedTitleProgress = getProgressFromTitle(tl->title);
  tl->hasCachedTitleProgress = true;
  return tl->cachedTitleProgress;
}

ProgressInfo ProgressTracker::getProgress(const TaskbarAppEntry &entry,
                                          const std::string &desktopId) const {
  for (const auto &tl : entry.toplevels) {
    if (!tl || tl->title.empty())
      continue;
    ProgressInfo tp = getCachedToplevelTitleProgress(tl);
    if (tp.active)
      return tp;
  }

  if (progressMap_.empty()) {
    return ProgressInfo{};
  }

  std::string cands[6];
  int candCount = 0;
  auto pushCand = [&](const std::string &raw) {
    if (raw.empty() || candCount >= 6)
      return;
    for (int i = 0; i < candCount; ++i) {
      if (cands[i] == raw)
        return;
    }
    cands[candCount++] = raw;
  };
  auto pushCandidates = [&](std::string id) {
    id = DesktopEntries::toLower(id);
    if (id.empty())
      return;
    pushCand(id);
    std::string noHash = stripHexHashSuffix(id);
    if (noHash != id)
      pushCand(noHash);
    size_t dot = noHash.rfind('.');
    if (dot != std::string::npos && dot + 1 < noHash.size()) {
      pushCand(noHash.substr(dot + 1));
    }
  };

  pushCandidates(entry.appId);
  if (!desktopId.empty()) {
    std::string d = DesktopEntries::toLower(desktopId);
    if (d.size() > 8 && d.compare(d.size() - 8, 8, ".desktop") == 0)
      d.resize(d.size() - 8);
    pushCandidates(d);
  }

  for (int i = 0; i < candCount; ++i) {
    auto it = progressMap_.find(cands[i]);
    if (it != progressMap_.end())
      return it->second;
  }

  for (const auto &kv : progressMap_) {
    for (int i = 0; i < candCount; ++i) {
      const auto &cand = cands[i];
      if (cand.size() >= 3 && (cand.find(kv.first) != std::string::npos ||
                               kv.first.find(cand) != std::string::npos)) {
        return kv.second;
      }
    }
  }

  return ProgressInfo{};
}

} // namespace ldock

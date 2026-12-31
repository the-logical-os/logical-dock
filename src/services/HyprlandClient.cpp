#include "services/HyprlandClient.hpp"
#include "services/DesktopEntries.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <nlohmann/json.hpp>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <unordered_set>

using json = nlohmann::json;

namespace ldock {

HyprlandClient::HyprlandClient() = default;

HyprlandClient::~HyprlandClient() {
  if (eventSockFd_ >= 0) {
    close(eventSockFd_);
    eventSockFd_ = -1;
  }
}

bool HyprlandClient::init() {
  const char *sig = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
  const char *runtime = std::getenv("XDG_RUNTIME_DIR");
  if (!sig || !*sig || !runtime || !*runtime)
    return false;

  instanceSig_ = sig;
  std::string base = std::string(runtime) + "/hypr/" + instanceSig_;
  sock1Path_ = base + "/.socket.sock";
  sock2Path_ = base + "/.socket2.sock";

  connectEventSocket();
  refreshState();
  return true;
}

bool HyprlandClient::connectEventSocket() {
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return false;

  struct sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (sock2Path_.size() >= sizeof(addr.sun_path)) {
    close(fd);
    return false;
  }
  std::strncpy(addr.sun_path, sock2Path_.c_str(), sizeof(addr.sun_path) - 1);

  if (connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) <
      0) {
    close(fd);
    return false;
  }
  eventSockFd_ = fd;
  return true;
}

std::string HyprlandClient::sendCommand(const std::string &cmd) const {
  if (sock1Path_.empty())
    return "";
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return "";

  struct sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (sock1Path_.size() >= sizeof(addr.sun_path)) {
    close(fd);
    return "";
  }
  std::strncpy(addr.sun_path, sock1Path_.c_str(), sizeof(addr.sun_path) - 1);

  if (connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) <
      0) {
    close(fd);
    return "";
  }

  struct timeval tv{};
  tv.tv_sec = 0;
  tv.tv_usec = 150000;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  size_t off = 0;
  while (off < cmd.size()) {
    ssize_t n = send(fd, cmd.data() + off, cmd.size() - off, MSG_NOSIGNAL);
    if (n > 0) {
      off += static_cast<size_t>(n);
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else {
      close(fd);
      return "";
    }
  }

  constexpr size_t kMaxResponseBytes = 4 * 1024 * 1024;
  std::string response;
  char buf[8192];
  while (response.size() < kMaxResponseBytes) {
    ssize_t n =
        read(fd, buf, std::min(sizeof(buf), kMaxResponseBytes - response.size()));
    if (n > 0) {
      response.append(buf, static_cast<size_t>(n));
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else {
      break;
    }
  }
  close(fd);
  return response;
}

void HyprlandClient::dispatch(const std::string &args) const {
  sendCommand("dispatch " + args);
}

bool HyprlandClient::shouldRefreshForEvent(std::string_view ev) {
  // Query j/clients + j/monitors on workspace, monitor, active window, window
  // lifecycle, or fullscreen changes. Ignore noisy events like windowtitle,
  // openlayer/closelayer.
  return ev == "fullscreen" || ev == "activewindow" || ev == "activewindowv2" ||
         ev == "workspace" || ev == "workspacev2" || ev == "activespecial" ||
         ev == "activespecialv2" || ev == "focusedmon" ||
         ev == "focusedmonv2" || ev == "openwindow" || ev == "closewindow" ||
         ev == "movewindow" || ev == "movewindowv2" || ev == "moveworkspace" ||
         ev == "moveworkspacev2" || ev == "monitoradded" ||
         ev == "monitoraddedv2" || ev == "monitorremoved";
}

void HyprlandClient::setSnapshotState(std::vector<HyprMonitorInfo> monitors,
                                      std::vector<HyprClientInfo> clients) {
  monitors_ = std::move(monitors);
  clients_ = std::move(clients);
}

void HyprlandClient::processEvents() {
  if (eventSockFd_ < 0)
    return;
  char buf[4096];
  bool needRefresh = false;
  while (true) {
    ssize_t n = read(eventSockFd_, buf, sizeof(buf));
    if (n > 0) {
      eventBuf_.append(buf, n);
    } else if (n == 0) {
      close(eventSockFd_);
      eventSockFd_ = -1;
      break;
    } else {
      break;
    }
  }

  size_t start = 0;
  size_t nl = 0;
  while ((nl = eventBuf_.find('\n', start)) != std::string::npos) {
    size_t sep = eventBuf_.find(">>", start);
    if (sep != std::string::npos && sep < nl) {
      std::string_view ev(eventBuf_.data() + start, sep - start);
      if (shouldRefreshForEvent(ev)) {
        needRefresh = true;
      }
    }
    start = nl + 1;
  }
  if (start > 0) {
    eventBuf_.erase(0, start);
  } else if (eventBuf_.size() > 262144) {
    eventBuf_.clear();
  }

  if (needRefresh) {
    std::vector<std::pair<std::string, bool>> prevFs;
    prevFs.reserve(monitors_.size());
    for (const auto &m : monitors_) {
      prevFs.emplace_back(m.name, monitorHasFullscreen(m.name));
    }

    refreshState();

    bool fsChanged = (prevFs.size() != monitors_.size());
    if (!fsChanged) {
      for (size_t i = 0; i < monitors_.size(); ++i) {
        if (monitors_[i].name != prevFs[i].first ||
            monitorHasFullscreen(monitors_[i].name) != prevFs[i].second) {
          fsChanged = true;
          break;
        }
      }
    }
    if (fsChanged && onStateChanged) {
      onStateChanged();
    }
  }
}

void HyprlandClient::refreshState() {
  std::string clientsJson = sendCommand("j/clients");
  std::string monitorsJson = sendCommand("j/monitors");

  if (!clientsJson.empty()) {
    try {
      json jc = json::parse(clientsJson);
      if (jc.is_array()) {
        clients_.clear();
        clients_.reserve(jc.size());
        for (const auto &item : jc) {
          HyprClientInfo c;
          c.address = item.value("address", "");
          c.className = item.value("class", "");
          c.initialClass = item.value("initialClass", "");
          c.pid = item.value("pid", 0);
          if (item.contains("workspace") && item["workspace"].is_object()) {
            c.workspaceId = item["workspace"].value("id", 0);
          }
          c.monitorId = item.value("monitor", -1);
          if (item.contains("fullscreen")) {
            const auto &fs = item["fullscreen"];
            if (fs.is_number_integer())
              c.fullscreen = fs.get<int>();
            else if (fs.is_boolean())
              c.fullscreen = fs.get<bool>() ? 2 : 0;
          }
          c.mapped = item.value("mapped", true);
          c.hidden = item.value("hidden", false);
          clients_.push_back(std::move(c));
        }
      }
    } catch (...) {
    }
  }

  if (!monitorsJson.empty()) {
    try {
      json jm = json::parse(monitorsJson);
      if (jm.is_array()) {
        monitors_.clear();
        monitors_.reserve(jm.size());
        for (const auto &item : jm) {
          HyprMonitorInfo m;
          m.id = item.value("id", 0);
          m.name = item.value("name", "");
          m.x = item.value("x", 0);
          m.y = item.value("y", 0);
          m.width = item.value("width", 0);
          m.height = item.value("height", 0);
          m.scale = item.value("scale", 1.0);
          m.transform = item.value("transform", 0);
          if (item.contains("activeWorkspace") &&
              item["activeWorkspace"].is_object()) {
            m.activeWorkspaceId = item["activeWorkspace"].value("id", 0);
          }
          monitors_.push_back(std::move(m));
        }
      }
    } catch (...) {
    }
  }
}

bool HyprlandClient::monitorHasFullscreen(
    const std::string &monitorName) const {
  int activeWs = 0;
  bool found = false;
  for (const auto &m : monitors_) {
    if (m.name == monitorName) {
      activeWs = m.activeWorkspaceId;
      found = true;
      break;
    }
  }
  if (!found && !monitors_.empty()) {
    activeWs = monitors_[0].activeWorkspaceId;
  }
  for (const auto &c : clients_) {
    if (c.workspaceId == activeWs && c.mapped && !c.hidden &&
        isTrueFullscreenMode(c.fullscreen)) {
      return true;
    }
  }
  return false;
}

int HyprlandClient::layerBottomOffset(const std::string &monitorName,
                                      const std::string &layerNamespace) const {
  if (sock1Path_.empty())
    return 0;
  std::string layersJson = sendCommand("j/layers");
  if (layersJson.empty())
    return 0;

  try {
    json jl = json::parse(layersJson);
    if (!jl.is_object())
      return 0;

    std::string targetMon = monitorName;
    if (targetMon.empty() || !jl.contains(targetMon)) {
      if (!monitors_.empty() && jl.contains(monitors_[0].name)) {
        targetMon = monitors_[0].name;
      } else {
        return 0;
      }
    }

    int monY = 0;
    int monLogH = 0;
    for (const auto &m : monitors_) {
      if (m.name == targetMon) {
        monY = m.y;
        double rawH = (m.transform % 2 == 1) ? static_cast<double>(m.width)
                                             : static_cast<double>(m.height);
        double sc = (m.scale > 0.05) ? m.scale : 1.0;
        monLogH = static_cast<int>(std::round(rawH / sc));
        break;
      }
    }
    if (monLogH <= 0)
      return 0;

    const auto &monObj = jl[targetMon];
    if (!monObj.is_object() || !monObj.contains("levels") ||
        !monObj["levels"].is_object()) {
      return 0;
    }

    int selfPid = static_cast<int>(getpid());
    int fallbackOffset = -1;
    for (const auto &lvlKv : monObj["levels"].items()) {
      if (!lvlKv.value().is_array())
        continue;
      for (const auto &layer : lvlKv.value()) {
        if (!layer.is_object())
          continue;
        if (layer.value("namespace", "") != layerNamespace)
          continue;
        int ly = layer.value("y", 0);
        int lh = layer.value("h", 0);
        int lpid = layer.value("pid", 0);
        int offset = std::max(0, (monY + monLogH) - (ly + lh));
        if (lpid == selfPid) {
          return offset;
        }
        if (fallbackOffset < 0) {
          fallbackOffset = offset;
        }
      }
    }
    return fallbackOffset >= 0 ? fallbackOffset : 0;
  } catch (...) {
  }

  return 0;
}

std::vector<int> HyprlandClient::pidsForApp(const std::string &appId) const {
  std::string low = DesktopEntries::toLower(appId);
  std::unordered_set<int> pids;
  for (const auto &c : clients_) {
    if (DesktopEntries::toLower(c.className) == low ||
        DesktopEntries::toLower(c.initialClass) == low) {
      if (c.pid > 0)
        pids.insert(c.pid);
    }
  }
  return std::vector<int>(pids.begin(), pids.end());
}

std::vector<std::string>
HyprlandClient::addressesForApp(const std::string &appId) const {
  std::string low = DesktopEntries::toLower(appId);
  std::vector<std::string> out;
  for (const auto &c : clients_) {
    if (DesktopEntries::toLower(c.className) == low ||
        DesktopEntries::toLower(c.initialClass) == low) {
      if (!c.address.empty())
        out.push_back(c.address);
    }
  }
  return out;
}

} // namespace ldock

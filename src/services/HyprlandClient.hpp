#pragma once

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ldock {

struct HyprClientInfo {
  std::string address;
  std::string className;
  std::string initialClass;
  int pid = 0;
  int workspaceId = 0;
  int monitorId = -1;
  bool fullscreen = false;
};

struct HyprMonitorInfo {
  int id = 0;
  std::string name;
  int activeWorkspaceId = 0;
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  double scale = 1.0;
  int transform = 0;
};

class HyprlandClient {
public:
  HyprlandClient();
  ~HyprlandClient();

  bool init();
  int eventFd() const { return eventSockFd_; }
  void processEvents();

  void refreshState();
  bool monitorHasFullscreen(const std::string &monitorName) const;
  int layerBottomOffset(const std::string &monitorName,
                        const std::string &layerNamespace) const;
  std::vector<int> pidsForApp(const std::string &appId) const;
  std::vector<std::string> addressesForApp(const std::string &appId) const;

  std::string sendCommand(const std::string &cmd) const;
  void dispatch(const std::string &args) const;

  std::function<void()> onStateChanged;

private:
  bool connectEventSocket();

  std::string instanceSig_;
  std::string sock1Path_;
  std::string sock2Path_;
  int eventSockFd_ = -1;
  std::string eventBuf_;

  std::vector<HyprClientInfo> clients_;
  std::vector<HyprMonitorInfo> monitors_;
};

} // namespace ldock

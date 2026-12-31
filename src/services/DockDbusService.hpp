#pragma once

#include <functional>
#include <gio/gio.h>

namespace ldock {

class DockDbusService {
public:
  static constexpr const char *kServiceName = "org.logical.Dock";
  static constexpr const char *kObjectPath = "/org/logical/Dock";
  static constexpr const char *kInterfaceName = "org.logical.Dock";

  DockDbusService() = default;
  ~DockDbusService();
  DockDbusService(const DockDbusService &) = delete;
  DockDbusService &operator=(const DockDbusService &) = delete;

  bool start();
  void stop();

  bool externalHidden() const { return externalHidden_; }
  void setExternalHidden(bool hidden);

  std::function<void(bool)> onExternalHiddenChanged;

private:
  static void onMethodCall(GDBusConnection *conn, const gchar *sender,
                           const gchar *objectPath, const gchar *ifaceName,
                           const gchar *methodName, GVariant *parameters,
                           GDBusMethodInvocation *invocation,
                           gpointer userData);

  GDBusConnection *bus_ = nullptr;
  GDBusNodeInfo *nodeInfo_ = nullptr;
  guint regId_ = 0;
  guint ownedNameId_ = 0;
  bool externalHidden_ = false;
};

} // namespace ldock

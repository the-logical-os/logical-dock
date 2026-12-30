#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <functional>
#include <gio/gio.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace ldock {

class ProgressTracker {
public:
  ProgressTracker();
  ~ProgressTracker();

  bool start();
  void stop();

  ProgressInfo getProgress(const TaskbarAppEntry &entry,
                           const std::string &desktopId) const;

  std::function<void()> onProgressChanged;

private:
  struct KdeJob {
    std::string path;
    std::string appId;
    std::string sender;
    guint regId = 0;
    uint64_t totalAmount = 0;
    uint64_t processedAmount = 0;
    ProgressInfo info{-1.0, true, true};
  };

  void recomputeEffectiveProgress(bool notify);
  void updateNameOwnerWatch();
  void removeKdeJob(const std::string &path, bool notify);
  std::string serializeStateJson() const;

  static void onDockMethodCall(GDBusConnection *conn, const gchar *sender,
                               const gchar *objectPath,
                               const gchar *interfaceName,
                               const gchar *methodName, GVariant *parameters,
                               GDBusMethodInvocation *invocation,
                               gpointer userData);
  static void
  onJobServerMethodCall(GDBusConnection *conn, const gchar *sender,
                        const gchar *objectPath, const gchar *interfaceName,
                        const gchar *methodName, GVariant *parameters,
                        GDBusMethodInvocation *invocation, gpointer userData);
  static void onJobViewMethodCall(GDBusConnection *conn, const gchar *sender,
                                  const gchar *objectPath,
                                  const gchar *interfaceName,
                                  const gchar *methodName, GVariant *parameters,
                                  GDBusMethodInvocation *invocation,
                                  gpointer userData);
  static void onUnitySignal(GDBusConnection *conn, const gchar *senderName,
                            const gchar *objectPath, const gchar *interfaceName,
                            const gchar *signalName, GVariant *parameters,
                            gpointer userData);
  static void onNameOwnerChanged(GDBusConnection *conn, const gchar *senderName,
                                 const gchar *objectPath,
                                 const gchar *interfaceName,
                                 const gchar *signalName, GVariant *parameters,
                                 gpointer userData);

  GDBusConnection *bus_ = nullptr;
  GDBusNodeInfo *dockNodeInfo_ = nullptr;
  GDBusNodeInfo *jobServerNodeInfo_ = nullptr;
  GDBusNodeInfo *jobViewNodeInfo_ = nullptr;

  guint dockRegId_ = 0;
  guint jobServerRegId_ = 0;
  guint unitySubId_ = 0;
  guint nameOwnerSubId_ = 0;
  std::vector<guint> ownedNameIds_;

  uint64_t nextJobId_ = 1;
  std::unordered_map<std::string, KdeJob> kdeJobs_;
  std::unordered_map<std::string, std::string> unitySenderByAppId_;

  // Explicit D-Bus progress sources merged into progressMap_
  std::unordered_map<std::string, ProgressInfo> explicitProgress_;
  std::unordered_map<std::string, ProgressInfo> progressMap_;
};

} // namespace ldock

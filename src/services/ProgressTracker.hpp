#pragma once

#include "core/Types.hpp"
#include "services/HyprlandClient.hpp"

#include <cstdint>
#include <functional>
#include <gio/gio.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ldock {

class ProgressTracker {
public:
  ProgressTracker();
  ~ProgressTracker();

  bool start();
  void stop();

  int inotifyFd() const { return dlInotifyFd_; }
  void processInotify();

  void tick(uint64_t nowMs,
            const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels,
            const HyprlandClient &hypr, bool anyDockVisible);
  uint64_t
  nextWakeupMs(uint64_t nowMs,
               const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels,
               bool anyDockVisible) const;

  static ProgressInfo getProgressFromTitle(const std::string &title);
  static ProgressInfo
  getCachedToplevelTitleProgress(const std::shared_ptr<ToplevelInfo> &tl);
  ProgressInfo getProgress(const TaskbarAppEntry &entry,
                           const std::string &desktopId) const;

  static bool isTerminalAppId(const std::string &appId);
  static bool
  hasOpenTerminal(const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels);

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

  void setupDownloadsWatch();
  void scanDownloadsDirectory(bool notify);
  void checkActiveTerminals(
      const std::vector<std::shared_ptr<ToplevelInfo>> &toplevels,
      const HyprlandClient &hypr);
  void recomputeEffectiveProgress(bool notify);
  void updateNameOwnerWatch();

  std::string resolveSenderComm(const std::string &sender);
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
  static void onGtkPropertiesChanged(GDBusConnection *conn,
                                     const gchar *senderName,
                                     const gchar *objectPath,
                                     const gchar *interfaceName,
                                     const gchar *signalName,
                                     GVariant *parameters, gpointer userData);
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
  guint gtkPropsSubId_ = 0;
  guint nameOwnerSubId_ = 0;
  std::vector<guint> ownedNameIds_;

  uint64_t nextJobId_ = 1;
  std::unordered_map<std::string, KdeJob> kdeJobs_;
  std::unordered_map<std::string, std::string> senderCommCache_;
  std::unordered_map<std::string, std::string>
      gtkBusyBySender_; // sender -> comm

  // Layered progress sources merged into progressMap_
  std::unordered_map<std::string, ProgressInfo>
      explicitProgress_; // CLI / Unity
  std::unordered_set<std::string> busyTerminals_;
  bool hasChromeDownload_ = false;
  bool hasFirefoxDownload_ = false;
  std::unordered_map<std::string, ProgressInfo> progressMap_;

  // Downloads directory inotify watch (zero-polling .crdownload / .part
  // detection)
  std::string downloadsDir_;
  int dlInotifyFd_ = -1;
  int dlInotifyWd_ = -1;

  uint64_t lastTermCheckMs_ = 0;
};

} // namespace ldock

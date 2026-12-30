#include "services/ProgressTracker.hpp"
#include "services/DesktopEntries.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

namespace ldock {

namespace {

constexpr size_t kMaxKdeJobs = 128;
constexpr size_t kMaxExplicitEntries = 256;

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

  recomputeEffectiveProgress(false);
  return true;
}

void ProgressTracker::stop() {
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

  unitySenderByAppId_.clear();
  explicitProgress_.clear();
  progressMap_.clear();
}

void ProgressTracker::updateNameOwnerWatch() {
  if (!bus_)
    return;
  bool needWatch = !kdeJobs_.empty() || !unitySenderByAppId_.empty();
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

void ProgressTracker::recomputeEffectiveProgress(bool notify) {
  std::unordered_map<std::string, ProgressInfo> next;

  // 1. KDE JobViewV2 transfers
  for (const auto &kv : kdeJobs_) {
    if (kv.second.info.active) {
      next[kv.second.appId] = kv.second.info;
    }
  }

  // 2. Highest priority: Unity LauncherEntry & explicit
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
        self->unitySenderByAppId_.erase(key);
      } else if (self->explicitProgress_.find(key) !=
                     self->explicitProgress_.end() ||
                 self->explicitProgress_.size() < kMaxExplicitEntries) {
        bool ind = (prog < 0.0);
        self->explicitProgress_[key] =
            ProgressInfo{ind ? -1.0 : std::clamp(prog, 0.0, 1.0), ind, true};
        self->unitySenderByAppId_.erase(key);
      }
      self->updateNameOwnerWatch();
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
        self->unitySenderByAppId_.erase(key);
      } else if (self->explicitProgress_.find(key) !=
                     self->explicitProgress_.end() ||
                 self->explicitProgress_.size() < kMaxExplicitEntries) {
        self->explicitProgress_[key] = ProgressInfo{-1.0, true, true};
        self->unitySenderByAppId_.erase(key);
      }
      self->updateNameOwnerWatch();
      self->recomputeEffectiveProgress(true);
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
  } else if (m == "ClearProgress") {
    const gchar *appId = nullptr;
    g_variant_get(parameters, "(&s)", &appId);
    std::string key = normalizeProgressAppId(appId);
    if (!key.empty()) {
      self->explicitProgress_.erase(key);
      self->unitySenderByAppId_.erase(key);
      self->updateNameOwnerWatch();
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

  if (self->kdeJobs_.size() >= kMaxKdeJobs) {
    auto oldest = self->kdeJobs_.begin();
    if (oldest->second.regId != 0) {
      g_dbus_connection_unregister_object(conn, oldest->second.regId);
    }
    self->kdeJobs_.erase(oldest);
  }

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

void ProgressTracker::onUnitySignal(GDBusConnection *, const gchar *senderName,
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
    self->unitySenderByAppId_.erase(appId);
  } else if (progressVisible) {
    if (self->explicitProgress_.find(appId) == self->explicitProgress_.end() &&
        self->explicitProgress_.size() >= kMaxExplicitEntries) {
      return;
    }
    bool ind = (prog < 0.0) || (prog == 0.0 && indeterminateProp);
    self->explicitProgress_[appId] =
        ProgressInfo{ind ? -1.0 : std::clamp(prog, 0.0, 1.0), ind, true};
    if (senderName && *senderName) {
      self->unitySenderByAppId_[appId] = senderName;
    }
  }
  self->updateNameOwnerWatch();
  self->recomputeEffectiveProgress(true);
}

void ProgressTracker::onNameOwnerChanged(GDBusConnection *, const gchar *,
                                         const gchar *, const gchar *,
                                         const gchar *, GVariant *parameters,
                                         gpointer userData) {
  auto *self = static_cast<ProgressTracker *>(userData);
  if (!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(sss)")))
    return;
  const gchar *name = nullptr;
  const gchar *oldOwner = nullptr;
  const gchar *newOwner = nullptr;
  g_variant_get(parameters, "(&s&s&s)", &name, &oldOwner, &newOwner);
  if (!oldOwner || !*oldOwner || (newOwner && *newOwner))
    return;

  std::string vanished(oldOwner);
  bool changed = false;

  for (auto it = self->unitySenderByAppId_.begin();
       it != self->unitySenderByAppId_.end();) {
    if (it->second == vanished) {
      self->explicitProgress_.erase(it->first);
      it = self->unitySenderByAppId_.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }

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

ProgressInfo ProgressTracker::getProgress(const TaskbarAppEntry &entry,
                                          const std::string &desktopId) const {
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

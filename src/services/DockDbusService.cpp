#include "services/DockDbusService.hpp"

#include <string_view>

namespace ldock {

namespace {

const char *kDockServiceXml = R"XML(
<node>
  <interface name="org.logical.Dock">
    <method name="SetExternalHidden">
      <arg type="b" name="hidden" direction="in"/>
    </method>
    <method name="GetExternalHidden">
      <arg type="b" name="hidden" direction="out"/>
    </method>
  </interface>
</node>
)XML";

} // namespace

DockDbusService::~DockDbusService() { stop(); }

bool DockDbusService::start() {
  stop();
  GError *err = nullptr;
  bus_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
  if (err) {
    g_error_free(err);
    err = nullptr;
  }
  if (!bus_)
    return false;

  nodeInfo_ = g_dbus_node_info_new_for_xml(kDockServiceXml, nullptr);
  if (!nodeInfo_ || !nodeInfo_->interfaces || !nodeInfo_->interfaces[0]) {
    stop();
    return false;
  }

  static const GDBusInterfaceVTable kVTable = {
      onMethodCall, nullptr, nullptr, {nullptr}};
  regId_ = g_dbus_connection_register_object(
      bus_, kObjectPath, nodeInfo_->interfaces[0], &kVTable, this, nullptr,
      &err);
  if (err) {
    g_error_free(err);
    err = nullptr;
  }
  if (regId_ == 0) {
    stop();
    return false;
  }

  ownedNameId_ = g_bus_own_name_on_connection(
      bus_, kServiceName,
      static_cast<GBusNameOwnerFlags>(G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT |
                                      G_BUS_NAME_OWNER_FLAGS_REPLACE),
      nullptr, nullptr, nullptr, nullptr);
  return true;
}

void DockDbusService::stop() {
  if (ownedNameId_ != 0) {
    g_bus_unown_name(ownedNameId_);
    ownedNameId_ = 0;
  }
  if (bus_) {
    if (regId_ != 0) {
      g_dbus_connection_unregister_object(bus_, regId_);
      regId_ = 0;
    }
    g_object_unref(bus_);
    bus_ = nullptr;
  }
  if (nodeInfo_) {
    g_dbus_node_info_unref(nodeInfo_);
    nodeInfo_ = nullptr;
  }
}

void DockDbusService::setExternalHidden(bool hidden) {
  if (externalHidden_ == hidden)
    return;
  externalHidden_ = hidden;
  if (onExternalHiddenChanged)
    onExternalHiddenChanged(hidden);
}

void DockDbusService::onMethodCall(GDBusConnection *, const gchar *,
                                   const gchar *, const gchar *,
                                   const gchar *methodName,
                                   GVariant *parameters,
                                   GDBusMethodInvocation *invocation,
                                   gpointer userData) {
  auto *self = static_cast<DockDbusService *>(userData);
  std::string_view m(methodName ? methodName : "");
  if (m == "SetExternalHidden") {
    gboolean hidden = FALSE;
    g_variant_get(parameters, "(b)", &hidden);
    if (self)
      self->setExternalHidden(hidden != FALSE);
    g_dbus_method_invocation_return_value(invocation, nullptr);
  } else if (m == "GetExternalHidden") {
    gboolean hidden = (self && self->externalHidden()) ? TRUE : FALSE;
    g_dbus_method_invocation_return_value(invocation,
                                          g_variant_new("(b)", hidden));
  } else {
    g_dbus_method_invocation_return_dbus_error(
        invocation, "org.freedesktop.DBus.Error.UnknownMethod",
        "Unknown method");
  }
}

} // namespace ldock

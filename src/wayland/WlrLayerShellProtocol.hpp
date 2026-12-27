#pragma once

#include <wayland-client.h>

#define namespace wl_layer_shell_namespace_
extern "C" {
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
}
#undef namespace

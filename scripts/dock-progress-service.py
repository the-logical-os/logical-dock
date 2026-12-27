#!/usr/bin/python3
import ctypes
import glob
import json
import os
import signal
import sys

import dbus
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

SERVICE_NAME = "org.quickshell.DockProgress"
OBJECT_PATH = "/DockProgress"
INTERFACE_NAME = "org.quickshell.DockProgress"

progress_state = {}
last_emitted_json = ""
held_bus_names = []
sender_comm_cache = {}

KNOWN_TERMINALS = {
    "kitty",
    "alacritty",
    "foot",
    "wezterm",
    "konsole",
    "gnome-terminal-server",
    "ptyxis",
    "xfce4-terminal",
}
KNOWN_SHELLS = {"bash", "zsh", "fish", "sh"}
IGNORED_CMDS = {
    "vim",
    "nvim",
    "nano",
    "emacs",
    "less",
    "more",
    "man",
    "btop",
    "htop",
    "top",
    "nvtop",
    "lazygit",
}


def set_parent_death_signal():
    try:
        libc = ctypes.CDLL("libc.so.6")
        PR_SET_PDEATHSIG = 1
        libc.prctl(PR_SET_PDEATHSIG, signal.SIGTERM)
    except Exception:
        pass


def normalize_app_id(uri_or_name):
    if not uri_or_name:
        return ""
    name = str(uri_or_name).strip()
    if name.startswith("application://"):
        name = name[len("application://") :]
    if name.endswith(".desktop"):
        name = name[: -len(".desktop")]
    return name.lower()


def emit_state():
    global last_emitted_json
    current_json = json.dumps(progress_state)
    if current_json != last_emitted_json:
        last_emitted_json = current_json
        sys.stdout.write(current_json + "\n")
        sys.stdout.flush()


class DockProgressDBusService(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, OBJECT_PATH)

    @dbus.service.method(INTERFACE_NAME, in_signature="sdb", out_signature="")
    def SetProgress(self, app_id, progress, visible):
        key = normalize_app_id(app_id)
        if not key:
            return
        if not visible or progress < -1.0:
            progress_state.pop(key, None)
        else:
            prog = float(progress)
            indeterminate = prog < 0.0
            progress_state[key] = {
                "progress": prog if not indeterminate else -1.0,
                "indeterminate": indeterminate,
            }
        emit_state()

    @dbus.service.method(INTERFACE_NAME, in_signature="sb", out_signature="")
    def SetIndeterminate(self, app_id, visible):
        key = normalize_app_id(app_id)
        if not key:
            return
        if not visible:
            progress_state.pop(key, None)
        else:
            progress_state[key] = {"progress": -1.0, "indeterminate": True}
        emit_state()

    @dbus.service.method(INTERFACE_NAME, in_signature="s", out_signature="")
    def ClearProgress(self, app_id):
        key = normalize_app_id(app_id)
        if not key:
            return
        progress_state.pop(key, None)
        emit_state()

    @dbus.service.method(INTERFACE_NAME, in_signature="", out_signature="s")
    def GetState(self):
        return json.dumps(progress_state)


def handle_cli(bus, args):
    try:
        remote_obj = bus.get_object(SERVICE_NAME, OBJECT_PATH)
        iface = dbus.Interface(remote_obj, INTERFACE_NAME)
    except Exception as e:
        sys.stderr.write(f"Error connecting to {SERVICE_NAME}: {e}\n")
        sys.exit(1)

    cmd = args[1]
    if cmd == "set" and len(args) >= 4:
        app_id = args[2]
        prog = float(args[3])
        iface.SetProgress(app_id, prog, True)
    elif cmd in ("indeterminate", "loading") and len(args) >= 3:
        app_id = args[2]
        iface.SetIndeterminate(app_id, True)
    elif cmd in ("clear", "reset") and len(args) >= 3:
        app_id = args[2]
        iface.ClearProgress(app_id)
    elif cmd == "dump":
        print(iface.GetState())
    else:
        sys.stderr.write(
            "Usage: dock-progress-service.py [set <appId> <0.0-1.0|-1> | indeterminate <appId> | clear <appId> | dump]\n"
        )
        sys.exit(1)


def main():
    global held_bus_names
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()

    if len(sys.argv) > 1:
        handle_cli(bus, sys.argv)
        return

    # Standalone fallback daemon mode (logical-dock now embeds this natively in C++)
    set_parent_death_signal()
    try:
        held_bus_names.append(
            dbus.service.BusName(SERVICE_NAME, bus, replace_existing=True)
        )
    except Exception as e:
        sys.stderr.write(f"Warning: could not acquire {SERVICE_NAME}: {e}\n")

    DockProgressDBusService(bus)
    emit_state()

    loop = GLib.MainLoop()
    try:
        loop.run()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
